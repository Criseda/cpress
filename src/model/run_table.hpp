// RunTable: the bit histories of one context input, as HistoryTable keeps
// them, except that a context that has only ever gone one way is kept in a
// 30-bit run entry instead of a 16-byte slot. Codec 9's tables.
//
// Why runs. In a large table most contexts are seen once or a few times,
// and the same byte follows them each time. Such a context's slot is
// determined by its count: every node on the path of its byte is in the
// state that many equal bits give (state_table.hpp), and every other node
// is in state 0. So it can be kept as its check, the byte and the count, a
// fraction of a slot, and give back exactly the states a slot would hold.
// Where a table cannot fit all its contexts, the runs let it keep about
// twice as many (docs/stages/stage-11.md, D2).
//
// The table is an array of 64-byte lines, each of kWays ways of 16 bytes.
// A way is one of two things, told apart by byte 0:
//
//   slot   byte 0 the check (never 0), bytes 1 to 15 the states of nodes 1
//          to 15 of one nibble in one context, as in HistoryTable
//   group  byte 0 is 0; four run entries:
//            bytes 1 to 8    four 16-bit keys: a 14-bit check, whether the
//                            run is of a byte, and whether it is live
//            bytes 9 to 12   four values: a byte, or a nibble
//            bytes 13 to 15  four 6-bit counts
//
// A zeroed way is an empty group. A key's slot and runs share its line, so
// a lookup reads one cache line, and a group's four keys are one 8-byte
// load. Laid out as four 30-bit fields instead, the same entries cost 23%
// more time on enwik8 (stage 11's brief).
//
// A run is of a byte or of a nibble. A context new to the table starts as a
// run of the first byte it sees: two nibbles, one entry. When it sees
// another, it is promoted: the nibble that left the path gets a slot, built
// from the states its run implied and the bits just coded. A byte run whose
// first nibble left keeps its second nibble as a nibble run, under the key
// of that nibble's context; a byte run whose second nibble left keeps its
// first, as a nibble run. A second-nibble key that is new to the table
// starts as a nibble run likewise.
//
// A run selected is unpacked into a scratch slot in the table's last line,
// which no key reaches, and state() and update() use it as any slot, so
// the per-bit loop is HistoryTable's. The next select() settles it: if the
// nibble kept to the run's path, the count goes up, to kRunCap at most; if
// not, it is promoted.
//
// Which way goes. A way is worth what its slot has learned (node 1's count,
// as in HistoryTable) or the sum of its group's counts. A new slot takes
// the way worth least. A new entry takes the weakest entry of the line, or
// turns the weakest slot into a group if that slot is worth less than
// kSlotToGroup times the weakest entry's count.
//
// Keys are made by context_key() or with_marker(): marker 0 is a byte's
// first nibble, and kNibbleDone + the first nibble its second. RunTable
// reads that from a key: a first-nibble key may start a byte run.
//
// Memory: the bytes it is given, a whole number of lines, any number, not
// only a power of two: a key's line is the top 32 bits of its hash times
// the number of lines, over 2^32. On large pages where the platform grants
// them, and aligned to a cache line (table_allocator.hpp).
//
// Update rule: the state at the current node follows next_state(); the
// table changes at select(), as above.
//
// Technique: the slots and lines are lpaq1's hash table, as HistoryTable's.
// A context kept by its count while it is deterministic is paq8's "run
// model" in spirit, which predicts the byte a context last saw; here the
// run stands in for the slot exactly rather than predicting beside it.
#pragma once

#include "model/context_table.hpp"
#include "model/prefetch.hpp"
#include "model/state_table.hpp"
#include "model/table_allocator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace cpress::model {

// The state after n equal bits, from state 0, for each bit, and the n from
// which it stops moving: a run's count goes no higher.
struct RunStates {
    std::array<std::array<std::uint8_t, 2>, 64> state{};
    std::uint32_t cap = 0;
};

[[nodiscard]] constexpr RunStates make_run_states() noexcept {
    RunStates runs;
    for (std::uint32_t n = 1; n < runs.state.size(); ++n) {
        runs.state[n][0] = next_state(runs.state[n - 1][0], 0);
        runs.state[n][1] = next_state(runs.state[n - 1][1], 1);
        if (runs.state[n] == runs.state[n - 1]) {
            runs.cap = n - 1;
            return runs;
        }
    }
    return runs;
}

inline constexpr RunStates kRunStates = make_run_states();
static_assert(kRunStates.cap == kRunCap, "equal bits stop moving a state at the count cap");

class RunTable {
public:
    static constexpr std::size_t kSlotBytes = 16;
    static constexpr std::size_t kWays = 4;
    static constexpr std::size_t kLineBytes = kSlotBytes * kWays;
    static constexpr std::size_t kGroupEntries = 4;
    // A slot is turned into a group if it is worth less than this many
    // times the weakest entry's count. Chosen on enwik8 (stage 11's brief).
    static constexpr std::uint32_t kSlotToGroup = 3;

    // Two lines at least: one a key can reach and the scratch line.
    static constexpr std::uint64_t kMinBytes = 2 * kLineBytes;

    [[nodiscard]] static constexpr std::uint64_t memory_bytes(std::uint64_t bytes) noexcept {
        return bytes;
    }

    // Allocates `bytes` of empty lines, a whole number of them, at least
    // kMinBytes, and fewer than 2^32 lines. Throws std::bad_alloc if there
    // is no memory.
    explicit RunTable(std::uint64_t bytes)
        : lines_(static_cast<std::size_t>(bytes / kLineBytes) - 1),
          slots_(static_cast<std::size_t>(bytes / kSlotBytes)) {
        assert(bytes >= kMinBytes && bytes % kLineBytes == 0);
        assert(bytes / kLineBytes <= std::uint64_t{1} << 32);
    }

    // Chooses the slot that state() and update() use, until the next
    // select(): the key's own slot, or the scratch slot holding its run.
    // Settles the run selected before. Called once per nibble.
    void select(std::uint64_t key) noexcept {
        settle();
        const bool first_nibble = (key & kMarkerMask) == 0;
        key_ = key;
        selected_ = scratch();
        if (!first_nibble && byte_continues_) {
            // A byte's second nibble follows its first, under the key of the
            // nibble the first was.
            assert(key == (first_nibble_key_ | (kNibbleDone + first_nibble_)));
            byte_continues_ = false;
            select_second_nibble_of_byte_run();
            return;
        }
        byte_continues_ = false;
        if (first_nibble) first_nibble_key_ = key;

        const Location location = locate(key);
        const Found found = find(location);
        if (found.slot_ways != 0) {
            selected_ = (location.line * kWays) + first_set(found.slot_ways);
            return;
        }
        std::size_t entry = 0;
        if (found.entries != 0) {
            entry = (location.line * kWays * kGroupEntries) + first_set(found.entries);
        } else {
            entry = claim_entry(key);
            put_entry(entry, {.check = location.entry_check, .byte_run = first_nibble});
        }
        select_run(entry, location.entry_check, first_nibble);
    }

    // The line a select(key) would search.
    [[nodiscard]] const void* line_address(std::uint64_t key) const noexcept {
        return &slots_[locate(key).line * kWays];
    }

    // Starts loading the line of `key` into the cache, for a select(key) to
    // come. A hint: it changes nothing in the table.
    void prefetch(std::uint64_t key) const noexcept {
        model::prefetch(line_address(key));
    }

    // The state of `node`, 1 to 15, in the selected slot.
    [[nodiscard]] std::uint8_t state(std::uint32_t node) const noexcept {
        assert(node >= 1 && node < kNibbleDone);
        return slots_[selected_][node];
    }

    // Moves the state of `node` in the selected slot on by `bit`.
    void update(std::uint32_t node, int bit) noexcept {
        assert(node >= 1 && node < kNibbleDone);
        std::uint8_t& state = slots_[selected_][node];
        state = next_state(state, bit);
    }

    // How often the run selected has been seen before: 0 if a slot is
    // selected, or a run new to the table. Its path is the nodes whose
    // state is not 0.
    [[nodiscard]] std::uint32_t run_count() const noexcept {
        return pending_ != Pending::kNone ? pending_count_ : 0;
    }

    // For tests.
    [[nodiscard]] std::size_t line_count() const noexcept {
        return lines_;
    }
    [[nodiscard]] std::uint64_t selected_key() const noexcept {
        return key_;
    }
    [[nodiscard]] bool selected_scratch() const noexcept {
        return selected_ == scratch();
    }
    [[nodiscard]] const void* selected_address() const noexcept {
        return &slots_[selected_];
    }

private:
    // Byte 0 is the check or 0; then the states, or a group's entries.
    using Slot = std::array<std::uint8_t, kSlotBytes>;
    static constexpr std::size_t kCheckByte = 0;
    static constexpr std::size_t kKeysAt = 1;
    static constexpr std::size_t kValuesAt = kKeysAt + (2 * kGroupEntries);
    static constexpr std::size_t kCountsAt = kValuesAt + kGroupEntries;
    static constexpr std::uint32_t kCountBits = 6;
    static constexpr std::uint32_t kCountMask = (1U << kCountBits) - 1;
    static constexpr std::uint32_t kEntryCheckMask = 0x3FFF;  // 14 bits
    static constexpr std::uint32_t kByteRunBit = 0x4000;
    static constexpr std::uint32_t kLiveBit = 0x8000;
    static constexpr std::uint64_t kMarkerMask = (std::uint64_t{1} << kMarkerBits) - 1;
    static constexpr std::size_t kNone = ~std::size_t{0};
    static_assert(sizeof(Slot) * kWays == kCacheLineBytes, "a line is one cache line");
    static_assert(kCountsAt + ((kCountBits * kGroupEntries) / 8) == kSlotBytes,
                  "a group fills its way");
    static_assert(kRunCap <= kCountMask, "a count fits its bits");
    static_assert((kEntryCheckMask & (kByteRunBit | kLiveBit)) == 0);

    // A run entry, unpacked. A count of 0 is an empty entry, or one claimed
    // for a context whose first nibble is still being coded.
    struct Run {
        std::uint32_t check = 0;
        std::uint32_t value = 0;
        std::uint32_t count = 0;
        bool byte_run = false;
    };

    // What the selected scratch slot stands for, until settle().
    enum class Pending : std::uint8_t {
        kNone,        // a slot of the table is selected
        kByteFirst,   // the first nibble of a byte run
        kByteSecond,  // the second nibble of a byte run
        kNibble,      // a nibble run
    };

    // A key's place: its line, its check as a slot, and its check as an
    // entry, from other bits of the hash than the line's. A slot's check is
    // never 0, which marks a group.
    struct Location {
        std::size_t line;
        std::uint32_t slot_check;
        std::uint32_t entry_check;
    };

    [[nodiscard]] Location locate(std::uint64_t key) const noexcept {
        const std::uint64_t hash = key * kHashMultiplier;
        const std::uint32_t check = static_cast<std::uint32_t>(hash >> 24) & 0xFF;
        return {.line = static_cast<std::size_t>(((hash >> 32) * lines_) >> 32),
                .slot_check = check == 0 ? 1 : check,
                .entry_check = static_cast<std::uint32_t>(hash >> 8) & kEntryCheckMask};
    }

    // A bit per way of the line that is the key's slot, and a bit per entry
    // that is its live run, way * kGroupEntries + entry. Without branches:
    // that was no faster, but no slower, and says what is searched.
    struct Found {
        std::uint32_t slot_ways = 0;
        std::uint32_t entries = 0;
    };

    [[nodiscard]] Found find(const Location& location) const noexcept {
        Found found;
        const std::uint32_t wanted = location.entry_check | kLiveBit;
        for (std::size_t way = 0; way < kWays; ++way) {
            const std::size_t w = (location.line * kWays) + way;
            const std::uint32_t tag = slots_[w][kCheckByte];
            found.slot_ways |= static_cast<std::uint32_t>(tag == location.slot_check) << way;
            const auto group = static_cast<std::uint32_t>(tag == 0);
            const std::uint64_t keys = group_keys(w);
            for (std::size_t k = 0; k < kGroupEntries; ++k) {
                const auto entry_key =
                    static_cast<std::uint32_t>(keys >> (16 * k)) & (kLiveBit | kEntryCheckMask);
                const std::uint32_t hit = static_cast<std::uint32_t>(entry_key == wanted) & group;
                found.entries |= hit << ((way * kGroupEntries) + k);
            }
        }
        return found;
    }

    [[nodiscard]] static std::size_t first_set(std::uint32_t bits) noexcept {
        return static_cast<std::size_t>(std::countr_zero(bits));
    }

    [[nodiscard]] std::size_t scratch() const noexcept {
        return lines_ * kWays;
    }

    [[nodiscard]] bool is_group(std::size_t way) const noexcept {
        return slots_[way][kCheckByte] == 0;
    }

    // ---- A group's entries, by index: way * kGroupEntries + entry. ----

    [[nodiscard]] std::uint64_t group_keys(std::size_t way) const noexcept {
        std::uint64_t keys = 0;
        std::memcpy(&keys, &slots_[way][kKeysAt], sizeof keys);
        return keys;  // little-endian: entry k in bits 16k to 16k + 15
    }

    [[nodiscard]] std::uint32_t group_counts(std::size_t way) const noexcept {
        const Slot& slot = slots_[way];
        return slot[kCountsAt] | (std::uint32_t{slot[kCountsAt + 1]} << 8) |
               (std::uint32_t{slot[kCountsAt + 2]} << 16);
    }

    [[nodiscard]] static std::uint32_t count_of(std::uint32_t counts, std::size_t k) noexcept {
        return (counts >> (kCountBits * k)) & kCountMask;
    }

    [[nodiscard]] Run get_entry(std::size_t index) const noexcept {
        const std::size_t way = index / kGroupEntries;
        const std::size_t k = index % kGroupEntries;
        const Slot& slot = slots_[way];
        const std::uint32_t key =
            slot[kKeysAt + (2 * k)] | (std::uint32_t{slot[kKeysAt + (2 * k) + 1]} << 8);
        return {.check = key & kEntryCheckMask,
                .value = slot[kValuesAt + k],
                .count = count_of(group_counts(way), k),
                .byte_run = (key & kByteRunBit) != 0};
    }

    // An entry is live while its count is not 0.
    void put_entry(std::size_t index, const Run& run) noexcept {
        assert(run.check <= kEntryCheckMask && run.value <= 0xFF && run.count <= kRunCap);
        const std::size_t way = index / kGroupEntries;
        const std::size_t k = index % kGroupEntries;
        Slot& slot = slots_[way];
        const std::uint32_t key =
            run.check | (run.byte_run ? kByteRunBit : 0) | (run.count != 0 ? kLiveBit : 0);
        slot[kKeysAt + (2 * k)] = static_cast<std::uint8_t>(key);
        slot[kKeysAt + (2 * k) + 1] = static_cast<std::uint8_t>(key >> 8);
        slot[kValuesAt + k] = static_cast<std::uint8_t>(run.value);
        const std::uint32_t shift = kCountBits * static_cast<std::uint32_t>(k);
        const std::uint32_t counts =
            (group_counts(way) & ~(kCountMask << shift)) | (run.count << shift);
        slot[kCountsAt] = static_cast<std::uint8_t>(counts);
        slot[kCountsAt + 1] = static_cast<std::uint8_t>(counts >> 8);
        slot[kCountsAt + 2] = static_cast<std::uint8_t>(counts >> 16);
    }

    // ---- Choosing a run, and settling it. ----

    // Selects the run in `entry`, whose check is `check`, for a nibble that
    // is a byte's first if `first_nibble`.
    void select_run(std::size_t entry, std::uint32_t check, bool first_nibble) noexcept {
        const Run run = get_entry(entry);
        const bool byte_run = first_nibble && run.byte_run;
        pending_entry_ = entry;
        pending_check_ = check;
        pending_count_ = run.count;
        pending_nibble_ = byte_run ? (run.value >> 4) : (run.value & 0xF);
        pending_ = byte_run ? Pending::kByteFirst : Pending::kNibble;
        unpack(pending_nibble_, pending_count_);
    }

    // The second nibble of a byte run whose first nibble kept to its path:
    // the same entry, its low nibble.
    void select_second_nibble_of_byte_run() noexcept {
        const Run run = get_entry(pending_entry_);
        pending_count_ = run.count;
        pending_nibble_ = run.value & 0xF;
        pending_ = Pending::kByteSecond;
        unpack(pending_nibble_, pending_count_);
    }

    // Writes into the scratch slot the states of a context that has seen
    // `nibble` `count` times and nothing else.
    void unpack(std::uint32_t nibble, std::uint32_t count) noexcept {
        Slot& slot = slots_[scratch()];
        slot.fill(0);
        if (count == 0) return;
        std::uint32_t node = 1;
        for (int depth = 0; depth < 4; ++depth) {
            const std::uint32_t bit = (nibble >> (3 - depth)) & 1;
            slot[node] = kRunStates.state[count][bit];
            node = (node * 2) + bit;
        }
    }

    // The nibble a new run's scratch slot was coded with: from state 0,
    // each node on its path has seen one bit, and no other node has.
    [[nodiscard]] std::uint32_t coded_nibble() const noexcept {
        const Slot& slot = slots_[scratch()];
        std::uint32_t node = 1;
        for (int depth = 0; depth < 4; ++depth) {
            node = (node * 2) + (ones(slot[node]) != 0 ? 1U : 0U);
        }
        return node - kNibbleDone;
    }

    // Whether the scratch slot, unpacked from `nibble` seen `count` times,
    // has seen `nibble` once more: each node of its path one bit further.
    [[nodiscard]] bool kept_path(std::uint32_t nibble, std::uint32_t count) const noexcept {
        const Slot& slot = slots_[scratch()];
        const std::uint32_t next = std::min(count + 1, kRunCap);
        std::uint32_t node = 1;
        std::uint32_t same = 1;
        for (int depth = 0; depth < 4; ++depth) {
            const std::uint32_t bit = (nibble >> (3 - depth)) & 1;
            same &= static_cast<std::uint32_t>(slot[node] == kRunStates.state[next][bit]);
            node = (node * 2) + bit;
        }
        return same != 0;
    }

    // Ends the nibble the scratch slot stood for, if it stood for one. If
    // its entry was taken meanwhile, by a key of the same line, what it
    // learned is lost.
    void settle() noexcept {
        const Pending pending = pending_;
        pending_ = Pending::kNone;
        if (pending == Pending::kNone) return;
        const Run run = get_entry(pending_entry_);
        if (run.check != pending_check_) return;
        if (pending_count_ == 0) {
            settle_new(pending);
        } else if (kept_path(pending_nibble_, pending_count_)) {
            settle_kept(pending, run);
        } else {
            promote(pending, run);
        }
    }

    // A run seen for the first time: its entry learns what was coded.
    void settle_new(Pending pending) noexcept {
        const std::uint32_t coded = coded_nibble();
        switch (pending) {
            case Pending::kByteFirst:
                first_nibble_ = coded;
                byte_continues_ = true;
                return;
            case Pending::kByteSecond:
                put_entry(pending_entry_, {.check = pending_check_,
                                           .value = (first_nibble_ << 4) | coded,
                                           .count = 1,
                                           .byte_run = true});
                return;
            case Pending::kNibble:
                put_entry(pending_entry_, {.check = pending_check_, .value = coded, .count = 1});
                return;
            case Pending::kNone:
                return;
        }
    }

    // A run seen again, on its path: its count goes up, once per byte for a
    // byte run.
    void settle_kept(Pending pending, Run run) noexcept {
        if (pending == Pending::kByteFirst) {
            first_nibble_ = pending_nibble_;
            byte_continues_ = true;
            return;
        }
        run.count = std::min(pending_count_ + 1, kRunCap);
        put_entry(pending_entry_, run);
    }

    // A run that left its path: the nibble that left gets a slot, holding
    // the scratch slot's states, and what kept to the path stays a run.
    void promote(Pending pending, const Run& run) noexcept {
        switch (pending) {
            case Pending::kNibble:
                put_entry(pending_entry_, {});
                store_scratch(key_);
                return;
            case Pending::kByteFirst:
                put_entry(pending_entry_, {});
                store_scratch(first_nibble_key_);
                store_nibble_run(first_nibble_key_ | (kNibbleDone + pending_nibble_),
                                 run.value & 0xF, pending_count_);
                return;
            case Pending::kByteSecond:
                put_entry(pending_entry_, {.check = pending_check_,
                                           .value = first_nibble_,
                                           .count = std::min(pending_count_ + 1, kRunCap)});
                store_scratch(key_);
                return;
            case Pending::kNone:
                return;
        }
    }

    // Gives `key` a slot holding the scratch slot's states.
    void store_scratch(std::uint64_t key) noexcept {
        const std::size_t way = claim_slot(key);
        const std::uint8_t check = slots_[way][kCheckByte];
        slots_[way] = slots_[scratch()];
        slots_[way][kCheckByte] = check;
    }

    void store_nibble_run(std::uint64_t key, std::uint32_t nibble, std::uint32_t count) noexcept {
        const std::size_t entry = claim_entry(key);
        put_entry(entry, {.check = locate(key).entry_check, .value = nibble, .count = count});
    }

    // ---- Making room. ----

    // How much a slot has learned: the total count of its node 1 state.
    [[nodiscard]] static std::uint32_t priority(const Slot& slot) noexcept {
        return zeros(slot[1]) + ones(slot[1]);
    }

    // What a way is worth keeping: its slot's priority, or its group's
    // counts summed.
    [[nodiscard]] std::uint32_t way_worth(std::size_t way) const noexcept {
        if (!is_group(way)) return priority(slots_[way]);
        const std::uint32_t counts = group_counts(way);
        std::uint32_t sum = 0;
        for (std::size_t k = 0; k < kGroupEntries; ++k) sum += count_of(counts, k);
        return sum;
    }

    // The way of `key`'s slot: its own, or the way worth least (the first,
    // on a tie), cleared and given its check.
    [[nodiscard]] std::size_t claim_slot(std::uint64_t key) noexcept {
        const Location location = locate(key);
        const std::size_t first = location.line * kWays;
        for (std::size_t way = first; way < first + kWays; ++way) {
            if (slots_[way][kCheckByte] == location.slot_check) return way;
        }
        std::size_t least = first;
        for (std::size_t way = first + 1; way < first + kWays; ++way) {
            if (way_worth(way) < way_worth(least)) least = way;
        }
        slots_[least].fill(0);
        slots_[least][kCheckByte] = static_cast<std::uint8_t>(location.slot_check);
        return least;
    }

    // An entry for `key`, given its check and emptied: its own live entry,
    // or the weakest of the line (the first, on a tie), or the first of a
    // new group made of the weakest slot, if there are no groups or that
    // slot is worth less than kSlotToGroup times the weakest count.
    [[nodiscard]] std::size_t claim_entry(std::uint64_t key) noexcept {
        const Location location = locate(key);
        const std::size_t first = location.line * kWays;
        std::size_t chosen = find_entry(location);
        if (chosen == kNone) {
            std::size_t weakest = kNone;
            std::uint32_t weakest_count = 0;
            std::size_t weakest_slot = kNone;
            for (std::size_t way = first; way < first + kWays; ++way) {
                if (!is_group(way)) {
                    if (weakest_slot == kNone ||
                        priority(slots_[way]) < priority(slots_[weakest_slot])) {
                        weakest_slot = way;
                    }
                    continue;
                }
                const std::uint32_t counts = group_counts(way);
                for (std::size_t k = 0; k < kGroupEntries; ++k) {
                    if (weakest == kNone || count_of(counts, k) < weakest_count) {
                        weakest = (way * kGroupEntries) + k;
                        weakest_count = count_of(counts, k);
                    }
                }
            }
            const bool make_group =
                weakest == kNone || (weakest_slot != kNone && weakest_count > 0 &&
                                     priority(slots_[weakest_slot]) < kSlotToGroup * weakest_count);
            if (make_group) {
                slots_[weakest_slot].fill(0);  // an empty group
                weakest = weakest_slot * kGroupEntries;
            }
            chosen = weakest;
        }
        put_entry(chosen, {.check = location.entry_check});
        return chosen;
    }

    // The live entry of `location`'s key in its line, or kNone.
    [[nodiscard]] std::size_t find_entry(const Location& location) const noexcept {
        const std::uint32_t entries = find(location).entries;
        if (entries == 0) return kNone;
        return (location.line * kWays * kGroupEntries) + first_set(entries);
    }

    std::size_t lines_;  // that a key can reach; the scratch line follows them
    TableArray<Slot> slots_;
    std::size_t selected_ = 0;  // the slot state() and update() use

    // The run the scratch slot stands for, until settle().
    Pending pending_ = Pending::kNone;
    std::size_t pending_entry_ = 0;
    std::uint32_t pending_check_ = 0;
    std::uint32_t pending_count_ = 0;     // the times its nibble was seen before
    std::uint32_t pending_nibble_ = 0;    // the nibble its path is
    bool byte_continues_ = false;         // a byte run's first nibble settled, its second is next
    std::uint32_t first_nibble_ = 0;      // that first nibble
    std::uint64_t key_ = 0;               // the key selected
    std::uint64_t first_nibble_key_ = 0;  // the key of the byte's first nibble
};

}  // namespace cpress::model
