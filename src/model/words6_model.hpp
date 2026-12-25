// Words6Model: codec 10's model. It predicts each bit of a stream that is
// the word transform's text in some places and binary data in others, and is
// told which (switch_to()). It predicts from many contexts, mixes the
// predictions in two layers, and refines the mix.
//
//   tables    bit histories of eleven contexts, in RunTables, read through
//             state maps. Six of the contexts depend on what is coded:
//
//               in text                       in binary
//             0-3  orders 1 to 4              the same
//             4    order 5                    bytes 4 to 6 back
//             5    followers (followers.hpp)  bytes 3 and 4 back
//             6    order 7                    the byte above, and its column
//             7    the word so far            bytes 2 and 3 back
//             8    it and the word before     followers
//             9    classes of 12 bytes        the same
//             10   classes of 6 bytes         the top bits of 6 bytes
//
//   match     the byte that followed the last occurrence of the recent
//             bytes, predicted two ways (RecoveringMatchModel)
//   bias      a constant input
//
//   mixers    three LaneMixers mix two inputs from each table and those of
//             the match and bias, their weights chosen by the byte classes
//             and match, by a hash of the last two bytes, and by the word or
//             column; a final mixer mixes the three, its weights chosen by
//             which tables' runs the byte is still on
//   APMs      three refine the final mix, by the partial byte with the
//             classes, with the previous byte, and with a hash of the last
//             three bytes
//   flag      while a long match runs, a byte can be coded as one decision,
//             "the byte is the match's guess" (FlagModel)
//
// The byte above is the one a record back; the column is its place in the
// record (record_position.hpp).
//
// After each bit every part learns it, except that the first layer's
// mixers skip a bit the final mix predicted well, and the APMs one it was
// sure of.
//
// Lookahead: hints fetch memory early and change no prediction.
//
// Memory: set by the level, eight table bytes per byte of the stream; see
// memory_bytes(). At most 1,434 MiB, at level 22.
//
// Technique: the lpaq class, after Matt Mahoney's lpaq1 (2007); byte
// classes and per-bit weights after mcm; runs after paq8's run model; the
// record contexts after paq8l's recordModel.
#pragma once

#include "model/apm.hpp"
#include "model/byte_classes.hpp"
#include "model/context_table.hpp"
#include "model/flag_model.hpp"
#include "model/followers.hpp"
#include "model/lane_mixer.hpp"
#include "model/logistic.hpp"
#include "model/mixer.hpp"
#include "model/predictor.hpp"
#include "model/probability_map.hpp"
#include "model/record_position.hpp"
#include "model/recovering_match_model.hpp"
#include "model/run_table.hpp"
#include "model/word_hash.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace cpress::model {

// What a stretch of the stream holds.
enum class Contents : std::uint8_t { Text, Binary };

class Words6Model {
public:
    static constexpr std::size_t kTables = 11;

    // The level sets the tables' size (memory_bytes()).
    static constexpr int kMinLevel = 10;
    static constexpr int kMaxLevel = 22;

    // ---- Coding ----

    // Allocates everything for `level`, in [kMinLevel, kMaxLevel], ready for
    // text. Throws std::bad_alloc if there is no memory.
    explicit Words6Model(int level)
        : tables_(make_tables(level, std::make_index_sequence<kTables>())),
          maps_(make_maps(std::make_index_sequence<kTables>())),
          match_(match_buffer_bits(level), match_hash_bits(level), kTextMinMatch),
          flag_(flag_table_bits(level)) {
        keys_ = keys_of(context_, 0, 0);
        select_slots();
    }

    // Says what the bytes from here on hold. At a byte boundary, and at the
    // same one in both directions. Changes nothing learned.
    void switch_to(Contents contents) noexcept {
        assert(node_ == 1 && marker_ == kFirstNibble);  // at a byte boundary
        if (contents == contents_) return;
        contents_ = contents;
        match_.set_min_length(contents == Contents::Text ? kTextMinMatch : kBinaryMinMatch);
        records_.resume();
        keys_ = keys_of(context_, followers_key_, 0);
        select_weight_sets();
    }

    [[nodiscard]] std::uint32_t predict() noexcept {
        gather_inputs();
        layer_.by_classes.select((class_set_ * kByteDone) + partial_);
        layer_.by_order2.select((order2_hash_ * kByteDone) + partial_);
        layer_.by_place.select((place_set_ * kByteDone) + partial_);
        layer_.final_mixer.select((run_selection() * kByteDone) + partial_);
        const std::uint32_t mixed =
            layer_.final_mixer.mix({layer_.by_classes.mix(inputs_), layer_.by_order2.mix(inputs_),
                                    layer_.by_place.mix(inputs_)});
        const std::int32_t mixed_st = stretch(mixed);
        mixed_ = mixed;
        apms_skipped_ = mixed_st > kApmSkipStretch || mixed_st < -kApmSkipStretch;
        if (apms_skipped_) return mixed;

        // Each term is in [kProbMin, kProbMax], so their mean is.
        const std::uint32_t by_classes =
            apms_.by_classes.refine(mixed_st, (class_pair_ * kByteDone) + partial_);
        const std::uint32_t by_previous =
            apms_.by_previous.refine(mixed_st, previous_byte_context(partial_, last_byte()));
        const std::uint32_t by_order3 =
            apms_.by_order3.refine(mixed_st, (order3_hash_ * kByteDone) + partial_);
        return (by_classes + by_previous + (2 * by_order3)) / 4;
    }

    // Not inlined, for speed: inlined into both coding loops, GCC's loops
    // ran about 10% slower with codec 9's. MSVC ignores the attribute.
    [[gnu::noinline]] void update(int bit) noexcept {
        assert(bit == 0 || bit == 1);
        prefetch_next_bit(bit);
        learn_mix(bit);
        for (std::size_t i = 0; i < kTables; ++i) {
            maps_[i].update(bit);
            tables_[i].update(node_, bit);
        }
        match_.update(bit);

        node_ = (node_ * 2) + static_cast<std::uint32_t>(bit);
        partial_ = (partial_ * 2) + static_cast<std::uint32_t>(bit);
        if (node_ < kNibbleDone) return;

        // A nibble is complete, and node_ is 16 + its value.
        if (marker_ == kFirstNibble) {
            marker_ = node_;  // exactly the second nibble's marker
            select_slots();
        } else {
            // The next byte's first slots wait for offer_flag(), so that a
            // byte the flag codes never selects them.
            settle_guess(partial_ - kByteDone);
            push_byte(partial_ - kByteDone);
            marker_ = kFirstNibble;
            partial_ = 1;
        }
        node_ = 1;
    }

    // ---- The flag (the Flagging concept, predictor.hpp) ----

    // At a byte boundary: whether this byte starts with a flag. If not, its
    // first slots are selected now.
    [[nodiscard]] bool offer_flag() noexcept {
        assert(node_ == 1 && marker_ == kFirstNibble);  // at a byte boundary
        guess_.reset();
        flag_coded_ = false;
        if (match_.length() >= kFlagMinLength) {
            guess_ = match_.predicted_byte(0);
            flag_p12_ = flag_.predict(context_.history, *guess_, match_.length());
            flag_coded_ = flag_p12_ >= kFlagGate;
        }
        if (!flag_coded_) select_slots();
        return flag_coded_;
    }

    // The byte the flag claims, and P(the byte is it) as a p12. Only after
    // offer_flag() returned true.
    [[nodiscard]] std::uint32_t guess() const noexcept {
        assert(flag_coded_ && guess_.has_value());
        return *guess_;
    }
    [[nodiscard]] std::uint32_t predict_flag() const noexcept {
        assert(flag_coded_);
        return flag_p12_;
    }

    // The flag's outcome. A hit is the whole byte: it joins the context and
    // the match, and nothing else learns it. A miss rules the guess out,
    // and the byte's eight bits follow.
    void update_flag(int hit) noexcept {
        assert(flag_coded_ && (hit == 0 || hit == 1));
        flag_.update(hit);
        if (hit != 0) {
            const std::uint32_t byte = *guess_;
            guess_.reset();
            push_byte(byte);
            return;
        }
        select_slots();
        excluded_ = guess_;
    }

    // Exclusion: after a flag that missed, the byte is not the guess, so
    // once seven of its bits are the guess's, the eighth is certain. Before
    // each bit: that bit, or nothing.
    [[nodiscard]] std::optional<int> forced_bit() const noexcept {
        // (kByteDone | guess) >> 1 is the guess's first seven bits after the
        // leading 1: the partial byte once seven bits have agreed with it.
        if (!excluded_.has_value() || partial_ != ((kByteDone | *excluded_) >> 1)) {
            return std::nullopt;
        }
        return static_cast<int>(~*excluded_ & 1);
    }

    // ---- Contexts and keys ----

    // What the bytes so far say by themselves. A context is the initial one
    // or the result of next_context().
    struct ByteContext {
        std::uint64_t history = 0;  // the last 8 bytes, newest in the low byte
        words::Words words;
        std::uint64_t classes = 0;      // their history (byte_classes.hpp)
        std::uint32_t word_length = 0;  // letters since a non-letter
    };

    // The context of the byte after `byte`, if `context` is the context of
    // `byte`.
    [[nodiscard]] static constexpr ByteContext next_context(const ByteContext& context,
                                                            std::uint32_t byte) noexcept {
        assert(byte <= 0xFF);
        return {.history = (context.history << 8) | byte,
                .words = words::next_words(context.words, byte),
                .classes = classes::next_history(context.classes, byte),
                .word_length = words::is_letter(byte) ? context.word_length + 1 : 0};
    }

    // Every table's key for a byte, before the nibble's marker.
    using Keys = std::array<std::uint64_t, kTables>;

    // The keys of the tables for one nibble of a byte with `keys`.
    [[nodiscard]] static constexpr Keys with_marker(const Keys& keys,
                                                    std::uint32_t marker) noexcept {
        Keys marked{};
        for (std::size_t i = 0; i < kTables; ++i) marked[i] = (keys[i] << kMarkerBits) | marker;
        return marked;
    }

    // The marker of the second nibble of `byte`: the node its first nibble
    // ends on (context_key()).
    [[nodiscard]] static constexpr std::uint32_t second_nibble_marker(std::uint32_t byte) noexcept {
        assert(byte <= 0xFF);
        return kNibbleDone + (byte >> 4);
    }

    // ---- Hints: fetching memory early ----

    // What coding the byte after `byte` will look up, if `byte` is the byte
    // about to be coded and `next` the one after it: every table's key at
    // both nibbles of `next`, and the context they come from.
    struct Lookahead {
        Keys first_nibble{};
        Keys second_nibble{};
        ByteContext context;
    };

    // Computed by the functions the model itself moves on with. Exact, but
    // for the byte above when `byte` completes a block that changes the
    // record length.
    [[nodiscard]] Lookahead lookahead(std::uint32_t byte, std::uint32_t next) const noexcept {
        const ByteContext after = next_context(context_, byte);
        const Keys keys = keys_after(after, byte);
        return {.first_nibble = with_marker(keys, kFirstNibble),
                .second_nibble = with_marker(keys, second_nibble_marker(next)),
                .context = after};
    }

    // A hint, and nothing else: fetches what coding the byte after `byte`
    // will touch, if `byte` is the byte about to be coded and `next` the one
    // after. Call it at a byte boundary. Changes nothing the model predicts.
    void prefetch_after(std::uint32_t byte, std::uint32_t next) const noexcept {
        assert(node_ == 1 && marker_ == kFirstNibble);  // at a byte boundary
        const Lookahead ahead = lookahead(byte, next);
        match_.prefetch_after(ahead.context.history);  // read as `byte` ends
        prefetch_slots(ahead.first_nibble);
        prefetch_slots(ahead.second_nibble);
        // If the match runs on through `byte`, the flag of the byte after it
        // will weigh the match's next guess.
        if (match_.length() != 0 && byte == match_.predicted_byte(0)) {
            flag_.prefetch(ahead.context.history, match_.predicted_byte(1));
        }
    }

    // prefetch_after() with the match model's guess for both bytes, if a
    // match is running; otherwise nothing. Call it at a byte boundary.
    void prefetch_from_match() const noexcept {
        if (match_.length() == 0) return;
        prefetch_after(match_.predicted_byte(0), match_.predicted_byte(1));
    }

    // A hint for a decoder, after each bit: `bits` of the byte are known.
    // Some lookups depend on bits not yet decoded; each is fetched once only
    // two candidates are left:
    //   kSecondNibbleBits  both possible second-nibble slots of every table
    //   kNextByteBits      both possible next bytes' first slots and match
    //                      entries; not while a match runs, since
    //                      prefetch_from_match() fetched for its guess
    void prefetch_decoded(int bits) const noexcept {
        if (bits == kSecondNibbleBits) {
            for (const Keys& keys : second_nibble_candidates()) prefetch_slots(keys);
        } else if (bits == kNextByteBits && match_.length() == 0) {
            for (const ByteContext& after : next_byte_candidates()) {
                match_.prefetch_after(after.history);
                const auto byte = static_cast<std::uint32_t>(after.history & 0xFF);
                prefetch_slots(with_marker(keys_after(after, byte), kFirstNibble));
            }
        }
    }

    // How many bits of a byte prefetch_decoded() waits for, each time.
    static constexpr int kSecondNibbleBits = 3;
    static constexpr int kNextByteBits = 7;

    // In every table, the second nibble's key for each first nibble still
    // possible when kSecondNibbleBits of it are known: the one whose last
    // bit is 0, then the one whose last bit is 1.
    [[nodiscard]] std::array<Keys, 2> second_nibble_candidates() const noexcept {
        assert(marker_ == kFirstNibble && (node_ >> kSecondNibbleBits) == 1);
        const std::uint32_t nibble = (node_ - (1U << kSecondNibbleBits)) * 2;
        return {with_marker(keys_, kNibbleDone + nibble),
                with_marker(keys_, kNibbleDone + nibble + 1)};
    }

    // The context after each byte still possible when kNextByteBits of it
    // are known: the byte whose last bit is 0, then the one whose last bit
    // is 1.
    [[nodiscard]] std::array<ByteContext, 2> next_byte_candidates() const noexcept {
        assert(marker_ != kFirstNibble && (partial_ >> kNextByteBits) == 1);
        const std::uint32_t byte = (partial_ - (1U << kNextByteBits)) * 2;
        return {next_context(context_, byte), next_context(context_, byte + 1)};
    }

    // ---- Sizes ----

    // The smallest level giving kTableBytesPerByte table bytes per byte of
    // the stream, and at least kSmallestChosenLevel.
    [[nodiscard]] static constexpr int level_for_size(std::uint64_t size) noexcept {
        int level = kSmallestChosenLevel;
        while (level < kMaxLevel && sized_tables_bytes(level) / kTableBytesPerByte < size) ++level;
        return level;
    }
    static constexpr std::uint64_t kTableBytesPerByte = 8;
    static constexpr int kSmallestChosenLevel = 17;

    // The match buffer is a quarter of what a table of 2^level slots takes;
    // each of its hash tables has half as many entries.
    [[nodiscard]] static constexpr int match_buffer_bits(int level) noexcept {
        return level + 2;
    }
    [[nodiscard]] static constexpr int match_hash_bits(int level) noexcept {
        return level - 1;
    }

    // log2 of each flag table's entries at `level`.
    [[nodiscard]] static constexpr int flag_table_bits(int level) noexcept {
        return level - 3;
    }

    // The bytes of table `table` at `level`. Orders 1 and 2 have too few
    // contexts to fill a large one; the others halve for each level below.
    [[nodiscard]] static constexpr std::uint64_t table_bytes(std::size_t table,
                                                             int level) noexcept {
        assert(level >= kMinLevel && level <= kMaxLevel);
        if (table < kFirstSizedTable) {
            return (std::uint64_t{1} << std::min(level, kMostSlotBits[table])) *
                   RunTable::kSlotBytes;
        }
        constexpr std::uint64_t kMiB = std::uint64_t{1} << 20;
        return (kTableMiB[table - kFirstSizedTable] * kMiB) >> (kMaxLevel - level);
    }

    // The bytes of every table but orders 1 and 2 at `level`.
    [[nodiscard]] static constexpr std::uint64_t sized_tables_bytes(int level) noexcept {
        std::uint64_t bytes = 0;
        for (std::size_t table = kFirstSizedTable; table < kTables; ++table) {
            bytes += table_bytes(table, level);
        }
        return bytes;
    }

    // Bytes a model at `level` allocates: every table, buffer, map and
    // weight.
    [[nodiscard]] static constexpr std::uint64_t memory_bytes(int level) noexcept {
        std::uint64_t bytes = 0;
        for (std::size_t table = 0; table < kTables; ++table) {
            bytes += RunTable::memory_bytes(table_bytes(table, level));
            bytes += ProbabilityMap::memory_bytes(kStateCount);
        }
        bytes +=
            RecoveringMatchModel::memory_bytes(match_buffer_bits(level), match_hash_bits(level));
        bytes += Followers::memory_bytes() + RecordPosition::memory_bytes();
        bytes += Flag::memory_bytes(flag_table_bits(level));
        bytes += Layers::memory_bytes() + Apms::memory_bytes();
        return bytes;
    }

    // ---- For tests ----

    using Table = RunTable;

    [[nodiscard]] const ByteContext& context() const noexcept {
        return context_;
    }
    [[nodiscard]] const Table& table(std::size_t i) const noexcept {
        return tables_[i];
    }
    // The record length found last, or 0.
    [[nodiscard]] std::uint64_t record_bytes() const noexcept {
        return records_.record_bytes();
    }

private:
    // ---- Tuning ----

    // How many bytes have to agree for a match.
    static constexpr std::uint32_t kTextMinMatch = 4;
    static constexpr std::uint32_t kBinaryMinMatch = 6;
    // The flag is consulted while a match has agreed this many bytes...
    static constexpr std::uint32_t kFlagMinLength = 12;
    // ...and coded if FlagModel gives the guess this p12 or more: 95%.
    static constexpr std::uint32_t kFlagGate = 3900;
    // The APMs are skipped when the mixer is over 99.7% sure.
    static constexpr std::int32_t kApmSkipStretch = 1500;
    // The first layer does not learn from a bit missed by less than this.
    static constexpr std::uint32_t kMixerSkipError = 20;
    // The bias input: one unit of ln odds, always.
    static constexpr std::int32_t kBiasStretch = kStretchOne;

    // ---- The tables ----

    // Each sized table's MiB at kMaxLevel, tables 2 to 10: codec 9's
    // division, which was tuned on enwik8.
    static constexpr std::size_t kFirstSizedTable = 2;
    static constexpr std::array<std::uint64_t, kTables - kFirstSizedTable> kTableMiB{
        64, 112, 216, 216, 216, 64, 192, 128, 24};
    // log2 of the most slots of orders 1 and 2.
    static constexpr std::array<int, kFirstSizedTable> kMostSlotBits{usable_slot_bits(1), 19};

    // The marker of a first-nibble slot; see context_key().
    static constexpr std::uint32_t kFirstNibble = 0;

    template <std::size_t... Index>
    [[nodiscard]] static std::array<RunTable, kTables> make_tables(
        int level, std::index_sequence<Index...> /*tables*/) {
        assert(level >= kMinLevel && level <= kMaxLevel);
        return {RunTable(table_bytes(Index, level))...};
    }

    template <std::size_t... Index>
    [[nodiscard]] static std::array<ProbabilityMap, kTables> make_maps(
        std::index_sequence<Index...> /*tables*/) {
        return {(static_cast<void>(Index), make_state_map())...};
    }

    // Points every table at its slot for the nibble about to be coded, and
    // classes the runs selected.
    void select_slots() noexcept {
        const Keys keys = with_marker(keys_, marker_);
        for (std::size_t i = 0; i < kTables; ++i) tables_[i].select(keys[i]);
        select_runs();
    }

    void prefetch_slots(const Keys& keys) const noexcept {
        for (std::size_t i = 0; i < kTables; ++i) tables_[i].prefetch(keys[i]);
    }

    // ---- Keys ----

    // Which table has which context. Table n - 1 has order n, up to
    // kSharedOrders, and kLongClassTable the classes of 12 bytes, whatever
    // is coded. The others change with it.
    static constexpr int kSharedOrders = 4;
    static constexpr std::size_t kLongClassTable = 9;
    struct TextTable {
        static constexpr std::size_t kOrder5 = 4;
        static constexpr std::size_t kFollowers = 5;
        static constexpr std::size_t kOrder7 = 6;
        static constexpr std::size_t kWord = 7;
        static constexpr std::size_t kBigram = 8;
        static constexpr std::size_t kShortClasses = 10;
    };
    struct BinaryTable {
        static constexpr std::size_t kBytes4To6 = 4;
        static constexpr std::size_t kBytes3And4 = 5;
        static constexpr std::size_t kAbove = 6;
        static constexpr std::size_t kBytes2And3 = 7;
        static constexpr std::size_t kFollowers = 8;
        static constexpr std::size_t kTopBits = 10;
    };

    // The low `count` bytes of `history`.
    [[nodiscard]] static constexpr std::uint64_t last_bytes(std::uint64_t history,
                                                            int count) noexcept {
        assert(count > 0 && count < 8);
        return history & ((std::uint64_t{1} << (8 * count)) - 1);
    }

    // A key from any `value`, spread so that the bits the marker pushes out
    // still count.
    [[nodiscard]] static constexpr std::uint64_t spread(std::uint64_t value) noexcept {
        constexpr std::uint64_t kSpreadKey = 0x9FB21C651E98DF25;  // arbitrary, odd
        return words::mix((value + 1) * kSpreadKey);
    }

    // Every table's key in `context`, that of the byte `ahead` bytes after
    // the one about to be coded: 0 or 1.
    //
    // For speed, the functions below fill in one set of keys. Returning
    // sets of their own, MSVC copied keys just stored narrow with wide
    // loads, which stalls (a failed store forward).
    [[nodiscard]] Keys keys_of(const ByteContext& context, std::uint64_t followers,
                               std::uint64_t ahead) const noexcept {
        Keys keys{};
        set_shared_keys(keys, context);
        if (contents_ == Contents::Text) {
            set_text_keys(keys, context, followers);
        } else {
            set_binary_keys(keys, context, followers, above_key(ahead));
        }
        return keys;
    }

    // The keys that are the same in text and in binary.
    static constexpr void set_shared_keys(Keys& keys, const ByteContext& context) noexcept {
        for (int order = 1; order <= kSharedOrders; ++order) {
            keys[static_cast<std::size_t>(order) - 1] = last_bytes(context.history, order);
        }
        keys[kLongClassTable] = classes::long_key(context.classes);
    }

    static constexpr void set_text_keys(Keys& keys, const ByteContext& context,
                                        std::uint64_t followers) noexcept {
        keys[TextTable::kOrder5] = last_bytes(context.history, 5);
        keys[TextTable::kFollowers] = followers;
        keys[TextTable::kOrder7] = last_bytes(context.history, 7);
        keys[TextTable::kWord] = words::word_key(context.words.word);
        keys[TextTable::kBigram] = words::bigram_key(context.words.word, context.words.previous);
        keys[TextTable::kShortClasses] = classes::short_key(context.classes);
    }

    static constexpr void set_binary_keys(Keys& keys, const ByteContext& context,
                                          std::uint64_t followers, std::uint64_t above) noexcept {
        constexpr std::uint64_t kTopBitsOfSix = 0xE0E0E0E0E0E0;
        const std::uint64_t history = context.history;
        keys[BinaryTable::kBytes4To6] = spread(last_bytes(history >> 24, 3));
        keys[BinaryTable::kBytes3And4] = spread(last_bytes(history >> 16, 2));
        keys[BinaryTable::kAbove] = above;
        keys[BinaryTable::kBytes2And3] = spread(last_bytes(history >> 8, 2));
        keys[BinaryTable::kFollowers] = followers;
        keys[BinaryTable::kTopBits] = spread(history & kTopBitsOfSix);
    }

    // The keys of the byte after `byte`, the byte being coded, whose context
    // is `after`.
    [[nodiscard]] Keys keys_after(const ByteContext& after, std::uint32_t byte) const noexcept {
        return keys_of(after, spread(followers_.context_after(context_.history, byte)), 1);
    }

    // The key of the byte above and its column, for the byte `ahead` bytes
    // after the one about to be coded: 0 or 1.
    [[nodiscard]] std::uint64_t above_key(std::uint64_t ahead) const noexcept {
        const RecordPosition::Place place = records_.place(ahead);
        return spread(match_.byte_back(place.above) | (place.column << 8));
    }

    // ---- The mixers' and APMs' contexts ----

    // A partial byte is 1 to 255: the bits so far, after a leading 1. Every
    // set below is chosen by it as well.
    static constexpr std::uint32_t kByteDone = 0x100;
    static constexpr std::size_t kClassPairs =
        std::size_t{classes::kClassCount} * classes::kClassCount;
    static constexpr std::uint32_t kMatchClasses = RecoveringMatchModel::kMixerContexts;

    // The first mixer's: the classes of the last two bytes, and the match's.
    static constexpr std::size_t kClassSets = kClassPairs * kMatchClasses;

    // The second mixer's and the third APM's: a hash of the last two bytes,
    // and of the last three.
    static constexpr int kHashBits = 12;
    static constexpr std::size_t kHashes = std::size_t{1} << kHashBits;

    // The third mixer's: in text the word's length, the last byte's class
    // and the match's; in binary the column.
    static constexpr std::uint32_t kWordLengthClasses = 6;
    static constexpr std::size_t kPlaceSets =
        std::size_t{kWordLengthClasses} * classes::kClassCount * kMatchClasses;

    // The final mixer's: run_selection()'s. None, or the highest of the run
    // tables whose run the byte is on, its count class, and whether a second
    // table's run is on it too.
    static constexpr std::size_t kFirstRunTable = 2;
    static constexpr std::size_t kRunTables = 5;
    static constexpr std::size_t kRunCountClasses = 3;
    static constexpr std::size_t kRunSelections = 1 + (2 * kRunTables * kRunCountClasses);

    // A kHashBits multiplicative hash of the low 32 bits of `bytes`.
    [[nodiscard]] static constexpr std::size_t hash_bytes(std::uint64_t bytes) noexcept {
        // Knuth's multiplicative hash constant, 2^32 over the golden ratio.
        constexpr std::uint32_t kGoldenRatio32 = 0x9E3779B1U;
        return (static_cast<std::uint32_t>(bytes) * kGoldenRatio32) >> (32 - kHashBits);
    }

    // A word's length, 0 to kWordLengthClasses - 1: no letters, 1, 2, 3 or
    // 4, 5 or 6, 7 or more.
    [[nodiscard]] static constexpr std::uint32_t word_length_class(std::uint32_t length) noexcept {
        if (length < 3) return length;
        if (length < 5) return 3;
        return length < 7 ? 4 : 5;
    }

    [[nodiscard]] std::uint32_t last_byte() const noexcept {
        return static_cast<std::uint32_t>(context_.history & 0xFF);
    }

    // The second APM's context: the partial byte and the byte before it.
    [[nodiscard]] static std::size_t previous_byte_context(std::uint32_t partial,
                                                           std::uint32_t previous_byte) noexcept {
        return partial + (std::size_t{kByteDone} * previous_byte);
    }

    // The weight sets of the byte about to be coded.
    void select_weight_sets() noexcept {
        class_pair_ = classes::last_two(context_.classes);
        class_set_ = (kMatchClasses * class_pair_) + match_.mixer_context();
        order2_hash_ = hash_bytes(context_.history & 0xFFFF);
        order3_hash_ = hash_bytes(context_.history & 0xFFFFFF);
        if (contents_ == Contents::Text) {
            const std::size_t length = word_length_class(context_.word_length);
            place_set_ = (((length * classes::kClassCount) + classes::class_of(last_byte())) *
                          kMatchClasses) +
                         match_.mixer_context();
        } else {
            place_set_ = static_cast<std::size_t>(records_.column_or_default() % kPlaceSets);
        }
    }

    // ---- Mixing ----

    // The first layer's inputs, by lane. A table gives two: its prediction
    // stretched, and how far it is from one half. The first carries a sure
    // prediction's weight, the second tells apart the unsure ones.
    static constexpr std::size_t kMatchLane = kTables;
    static constexpr std::size_t kBiasLane = kMatchLane + 1;
    static constexpr std::size_t kExpectedLane = kBiasLane + 1;
    static constexpr std::size_t kCentredLanes = 16;
    static_assert(kExpectedLane < kCentredLanes && kCentredLanes + kTables <= kRateLane);
    // Lanes 0 to kBiasLane start with a weight; the rest have to earn one.
    static constexpr std::size_t kWeightedInputs = kBiasLane + 1;

    void gather_inputs() noexcept {
        std::array<std::uint32_t, kTables> p{};
        for (std::size_t i = 0; i < kTables; ++i) p[i] = maps_[i].p12(tables_[i].state(node_));
        const RecoveringMatchModel::Prediction match = match_.predict(partial_);

        const auto st = [&](std::size_t i) { return stretch(p[i]); };
        const auto centred = [&](std::size_t i) {
            return (static_cast<std::int32_t>(p[i]) - static_cast<std::int32_t>(kProbOne / 2)) >> 1;
        };
        static_assert(kMatchLane == 11 && kBiasLane == 12 && kExpectedLane == 13);
        set_eight_lanes(inputs_, 0, {st(0), st(1), st(2), st(3), st(4), st(5), st(6), st(7)});
        set_eight_lanes(inputs_, 8,
                        {st(8), st(9), st(10), match.by_length, kBiasStretch, match.by_expected});
        set_eight_lanes(inputs_, kCentredLanes,
                        {centred(0), centred(1), centred(2), centred(3), centred(4), centred(5),
                         centred(6), centred(7)});
        set_eight_lanes(inputs_, kCentredLanes + 8, {centred(8), centred(9), centred(10)});
    }

    // The mixers and the APMs learn the bit, from what predict() left. The
    // first layer's mixers skip a bit predicted within kMixerSkipError; the
    // final mixer learns every bit; the APMs skip a bit predict() did not
    // give them.
    void learn_mix(int bit) noexcept {
        const std::uint32_t error = bit != 0 ? kProbOne - mixed_ : mixed_;
        if (error >= kMixerSkipError) {
            layer_.by_classes.update(inputs_, bit);
            layer_.by_order2.update(inputs_, bit);
            layer_.by_place.update(inputs_, bit);
        }
        layer_.final_mixer.update(bit);
        if (apms_skipped_) return;
        apms_.by_classes.update(bit);
        apms_.by_previous.update(bit);
        apms_.by_order3.update(bit);
    }

    // A hint: fetches the weight sets and APM curves the bit after `bit`
    // selects. Past the end of the byte, only the second APM's is known.
    void prefetch_next_bit(int bit) const noexcept {
        const std::uint32_t partial = (partial_ * 2) + static_cast<std::uint32_t>(bit);
        if (partial >= kByteDone) {
            apms_.by_previous.prefetch(previous_byte_context(1, partial - kByteDone));
            return;
        }
        apms_.by_previous.prefetch(previous_byte_context(partial, last_byte()));
        layer_.by_classes.prefetch((class_set_ * kByteDone) + partial);
        layer_.by_order2.prefetch((order2_hash_ * kByteDone) + partial);
        layer_.by_place.prefetch((place_set_ * kByteDone) + partial);
        apms_.by_order3.prefetch((order3_hash_ * kByteDone) + partial);
    }

    // ---- Runs ----

    // Each run table's selection for this nibble, 0 without a run. For
    // speed: a run's count is fixed for the nibble, so it is classed once
    // here, and run_selection() only asks which runs are on path.
    void select_runs() noexcept {
        for (std::size_t i = 0; i < kRunTables; ++i) {
            const std::uint32_t count = tables_[kFirstRunTable + i].run_count();
            run_selections_[i] =
                count == 0 ? 0 : 1 + (i * kRunCountClasses) + run_count_class(count);
        }
    }

    // The final mixer's selection for this bit. 0 if no run is on its path
    // (its state at the node is not 0); otherwise the highest one's table
    // and count class, and whether another is too.
    [[nodiscard]] std::size_t run_selection() const noexcept {
        // Branch-free, for speed: whether a run is on path is hard to
        // predict. `&` for `&&`; the last on path is the highest.
        std::size_t selection = 0;
        std::size_t on_path = 0;
        for (std::size_t i = 0; i < kRunTables; ++i) {
            const std::size_t run = run_selections_[i];
            const std::size_t on =
                static_cast<std::size_t>(run != 0) &
                static_cast<std::size_t>(tables_[kFirstRunTable + i].state(node_) != 0);
            on_path += on;
            selection = on != 0 ? run : selection;
        }
        return on_path > 1 ? selection + (kRunTables * kRunCountClasses) : selection;
    }

    // A run's count, seen once, two or three times, or four or more.
    [[nodiscard]] static constexpr std::size_t run_count_class(std::uint32_t count) noexcept {
        if (count == 1) return 0;
        return count < 4 ? 1 : 2;
    }

    // ---- Byte boundaries ----

    // At the end of a byte coded bit by bit. A guess the flag weighed but
    // did not code still teaches FlagModel whether it was right; a coded
    // flag learned at update_flag(). Either way, exclusion ends.
    void settle_guess(std::uint32_t byte) noexcept {
        if (guess_.has_value() && !flag_coded_) flag_.update(byte == *guess_ ? 1 : 0);
        guess_.reset();
        excluded_.reset();
    }

    // A whole byte has been coded: every context moves on, and the weight
    // sets and keys of the byte after it are chosen.
    void push_byte(std::uint32_t byte) noexcept {
        const ByteContext after = next_context(context_, byte);
        followers_key_ = spread(followers_.context_after(context_.history, byte));
        followers_.add(context_.history, byte);
        context_ = after;
        match_.push_byte(context_.history);
        if (contents_ == Contents::Text) {
            records_.skip();
        } else {
            records_.advance(match_);
        }
        keys_ = keys_of(context_, followers_key_, 0);
        select_weight_sets();
    }

    // ---- Data ----

    // The mixers: three of the inputs, and one of the three.
    struct Layers {
        LaneMixer by_classes{kClassSets * kByteDone, kWeightedInputs};
        LaneMixer by_order2{kHashes * kByteDone, kWeightedInputs};
        LaneMixer by_place{kPlaceSets * kByteDone, kWeightedInputs};
        Mixer<3, Rate::Decaying> final_mixer{kRunSelections * kByteDone};

        [[nodiscard]] static constexpr std::uint64_t memory_bytes() noexcept {
            return LaneMixer::memory_bytes(kClassSets * kByteDone) +
                   LaneMixer::memory_bytes(kHashes * kByteDone) +
                   LaneMixer::memory_bytes(kPlaceSets * kByteDone) +
                   Mixer<3, Rate::Decaying>::memory_bytes(kRunSelections * kByteDone);
        }
    };

    struct Apms {
        Apm by_classes{kClassPairs * kByteDone};
        Apm by_previous{std::size_t{256} * kByteDone};
        Apm by_order3{kHashes * kByteDone};

        [[nodiscard]] static constexpr std::uint64_t memory_bytes() noexcept {
            return Apm::memory_bytes((kClassPairs + 256 + kHashes) * kByteDone);
        }
    };

    // The flag model; its mixer's rate decays.
    using Flag = BasicFlagModel<Rate::Decaying>;

    std::array<RunTable, kTables> tables_;
    std::array<ProbabilityMap, kTables> maps_;  // the state map of each table
    RecoveringMatchModel match_;
    Followers followers_;
    Layers layer_;
    Apms apms_;
    Lanes inputs_{};  // the first layer's, for the bit being coded

    // The byte being coded: what it is predicted from, and what that
    // selects, each times kByteDone but for the partial byte.
    Contents contents_ = Contents::Text;
    ByteContext context_;
    std::uint64_t followers_key_ = 0;
    Keys keys_{};
    std::size_t class_pair_ = 0;
    std::size_t class_set_ = 0;
    std::size_t order2_hash_ = 0;
    std::size_t order3_hash_ = 0;
    std::size_t place_set_ = 0;

    // The bit being coded.
    std::uint32_t marker_ = kFirstNibble;  // which nibble is being coded; see context_key()
    std::uint32_t node_ = 1;               // position in that nibble's tree, 1 to 15
    std::uint32_t partial_ = 1;            // the byte's bits so far, after a leading 1
    std::array<std::size_t, kRunTables> run_selections_{};  // select_runs()'s, for this nibble
    std::uint32_t mixed_ = kProbOne / 2;                    // the final mixer's last output
    bool apms_skipped_ = false;  // whether the last predict() skipped the APMs

    // The flag's state.
    Flag flag_;
    std::optional<std::uint32_t> guess_;     // the guess FlagModel weighed for this byte
    std::optional<std::uint32_t> excluded_;  // the guess a coded flag ruled out
    std::uint32_t flag_p12_ = 0;             // FlagModel's P(the byte is the guess)
    bool flag_coded_ = false;                // whether this byte started with a flag

    RecordPosition records_;  // of binary data
};

static_assert(Words6Model::flag_table_bits(Words6Model::kMinLevel) >=
              BasicFlagModel<>::kMinTableBits);
static_assert(Predictor<Words6Model>);
// Without these, a hint or the flag whose signature drifted would leave the
// model short of the concept, the coding loops would quietly stop calling
// it, and every test of the output would still pass.
static_assert(Prefetching<Words6Model>);
static_assert(Flagging<Words6Model>);

}  // namespace cpress::model
