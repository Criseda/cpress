// FieldCoder: codes the symbols a message is made of, with the text
// model's parts (lpaq1's, after Matt Mahoney) and contexts the message
// model chooses.
//
// A symbol is a nibble or a byte, with an id (what it is: the top byte of a
// timestamp gap, the side of an order), four 64-bit contexts, and a prefix
// (what came before it in the field).
//
//   inputs  kInputs = 6: a HistoryTable and state map each
//   keys    mix(id, 0); mix(id, 1, prefix); mix(id, 2 + j, context[j], prefix)
//   mixer   weight set 2 * id, + 1 for a byte's second nibble
//   APM     context id * 256 + the symbol's bits so far
//   p12     (mixed + refined + 1) / 2
//
// A number is coded as its byte count, then its bytes, most significant
// first. A byte's id says which byte it is, and the prefix holds the bytes
// above it.
//
// Prefetching: the tables are far larger than the cache, so buckets and APM
// curves are fetched as soon as they are known (a nibble's six buckets
// together, a byte's second nibble's early, the encoder's next bytes ahead).
// Hints change nothing coded.
//
// Memory: six tables of 2^slot_bits 16-byte slots, on large pages where
// granted, plus maps, weights and APM; see memory_bytes().
#pragma once

#include "codec/two_way.hpp"
#include "model/apm.hpp"
#include "model/context_table.hpp"
#include "model/history_table.hpp"
#include "model/logistic.hpp"
#include "model/mixer.hpp"
#include "model/predictor.hpp"
#include "model/probability_map.hpp"
#include "model/state_table.hpp"

#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace cpress::itch {

// What a symbol is: its place in the model's list of symbols.
using Symbol = std::uint32_t;

inline constexpr std::size_t kContextCount = 4;
using Contexts = std::array<std::uint64_t, kContextCount>;

// The ids of a number of `width` bytes: `first` is its length, and
// `first + 1 + k` its byte k, counted from the least significant.
struct NumberField {
    Symbol first;
    int width;

    [[nodiscard]] constexpr Symbol length() const noexcept {
        return first;
    }
    [[nodiscard]] constexpr Symbol byte(int significance) const noexcept {
        return first + 1 + static_cast<Symbol>(significance);
    }
    // How many ids it takes.
    [[nodiscard]] constexpr Symbol ids() const noexcept {
        return static_cast<Symbol>(width) + 1;
    }
};

// The multipliers of mix(): arbitrary odd constants, the values the design
// was measured with.
inline constexpr std::uint64_t kMixOffset = 0x9E3779B97F4A7C15;
inline constexpr std::uint64_t kMixFirst = 0xD6E8FEB86659FD93;
inline constexpr std::uint64_t kMixSecond = 0x2545F4914F6CDD1D;

// A hash of two words. Unsigned, and wraps.
[[nodiscard]] constexpr std::uint64_t mix(std::uint64_t a, std::uint64_t b) noexcept {
    std::uint64_t hash = (a + kMixOffset) * kMixFirst;
    hash ^= hash >> 32;
    hash = (hash ^ b) * kMixSecond;
    return hash ^ (hash >> 29);
}
[[nodiscard]] constexpr std::uint64_t mix(std::uint64_t a, std::uint64_t b,
                                          std::uint64_t c) noexcept {
    return mix(mix(a, b), c);
}
[[nodiscard]] constexpr std::uint64_t mix(std::uint64_t a, std::uint64_t b, std::uint64_t c,
                                          std::uint64_t d) noexcept {
    return mix(mix(a, b, c), d);
}

// The bytes `u` needs: 0 for 0, 8 for anything of 2^56 or more.
[[nodiscard]] constexpr int bytes_needed(std::uint64_t u) noexcept {
    return (std::bit_width(u) + 7) / 8;
}

class FieldCoder {
public:
    static constexpr std::size_t kInputs = 2 + kContextCount;

    // For number(): model every byte of the number.
    static constexpr int kEveryByte = 8;

    [[nodiscard]] static constexpr std::uint64_t memory_bytes(int slot_bits,
                                                              std::size_t symbols) noexcept {
        std::uint64_t bytes = 0;
        for (std::size_t i = 0; i < kInputs; ++i) {
            bytes += model::HistoryTable::memory_bytes(slot_bits);
            bytes += model::ProbabilityMap::memory_bytes(model::kStateCount);
        }
        bytes += kWeightSetsPerSymbol * symbols * kInputs * sizeof(std::int32_t);  // the mixer
        bytes += model::Apm::memory_bytes(kApmContextsPerSymbol * symbols);
        return bytes;
    }

    // Allocates everything for `symbols` ids, with history tables of
    // 2^slot_bits slots. Throws std::bad_alloc if there is no memory.
    FieldCoder(int slot_bits, std::size_t symbols)
        : tables_(make_tables(slot_bits, std::make_index_sequence<kInputs>())),
          maps_(make_maps(std::make_index_sequence<kInputs>())),
          mixer_(kWeightSetsPerSymbol * symbols),
          apm_(kApmContextsPerSymbol * symbols),
          symbols_(symbols) {}

    // Each of the three below codes a value and returns it. When decoding,
    // the value passed in is ignored.

    // A symbol of four bits, in [0, 15].
    template <codec::TwoWayCoder C>
    [[nodiscard]] std::uint32_t nibble(C& coder, Symbol symbol, const Contexts& contexts,
                                       std::uint64_t prefix, std::uint32_t value) noexcept {
        return code_nibble(coder, symbol, keys(symbol, contexts, prefix), kFirstNibble, 1,
                           kFirstWeights, value, Then::Done);
    }

    // A symbol of eight bits, in [0, 255]: two nibbles, the second in the
    // context of the first.
    template <codec::TwoWayCoder C>
    [[nodiscard]] std::uint32_t byte(C& coder, Symbol symbol, const Contexts& contexts,
                                     std::uint64_t prefix, std::uint32_t value) noexcept {
        const Keys table_keys = keys(symbol, contexts, prefix);
        const std::uint32_t high = code_nibble(coder, symbol, table_keys, kFirstNibble, 1,
                                               kFirstWeights, value >> 4, Then::SecondNibble);
        // The first nibble ended on node kNibbleDone + high: that is the
        // second's marker, and the byte's bits so far after a leading 1.
        const std::uint32_t node = model::kNibbleDone + high;
        const std::uint32_t low = code_nibble(coder, symbol, table_keys, node, node, kSecondWeights,
                                              value & 0xF, Then::Done);
        return (high << 4) | low;
    }

    // `u`, below 2^(8 * field.width), as its length and then its bytes. Only
    // the first `modelled_bytes` are predicted; the rest cost one half per
    // bit and touch no table.
    //
    // A decoded length beyond the field's width is cut to it, so nothing is
    // indexed out of range, and valid() turns false.
    template <codec::TwoWayCoder C>
    [[nodiscard]] std::uint64_t number(C& coder, NumberField field, const Contexts& contexts,
                                       std::uint64_t u, int modelled_bytes) noexcept {
        assert(field.width >= 1 && field.width <= 8);
        assert(C::kDecoding || bytes_needed(u) <= field.width);
        if constexpr (!C::kDecoding) {
            const int needed = bytes_needed(u);
            if (needed > 0 && modelled_bytes > 0) {
                prefetch_byte(field.byte(needed - 1), contexts, static_cast<std::uint64_t>(needed),
                              byte_of(u, needed - 1));
            }
        }
        auto length = static_cast<int>(nibble(coder, field.length(), contexts, 0,
                                              static_cast<std::uint32_t>(bytes_needed(u))));
        if (length > field.width) {
            valid_ = false;
            length = field.width;
        }

        std::uint64_t number = 0;
        auto prefix = static_cast<std::uint64_t>(length);
        for (int i = 0; i < length; ++i) {
            const int significance = length - 1 - i;
            const std::uint32_t in = byte_of(u, significance);
            if constexpr (!C::kDecoding) {
                if (i + 1 < length && i + 1 < modelled_bytes) {
                    prefetch_byte(field.byte(significance - 1), contexts, mix(prefix, in),
                                  byte_of(u, significance - 1));
                }
            }
            const std::uint32_t out =
                i < modelled_bytes ? byte(coder, field.byte(significance), contexts, prefix, in)
                                   : unmodelled_byte(coder, in);
            if (i == 0 && out == 0) valid_ = false;  // the length said this byte was needed
            number = (number << 8) | out;
            prefix = mix(prefix, out);
        }
        return number;
    }

    // False once a decoder has seen something no encoder writes. It stays
    // false: the archive is corrupt, and the caller stops.
    [[nodiscard]] bool valid() const noexcept {
        return valid_;
    }
    // For the message model, which knows of more such things.
    void mark_invalid() noexcept {
        valid_ = false;
    }

    // For tests.
    [[nodiscard]] const model::HistoryTable& table(std::size_t i) const noexcept {
        return tables_[i];
    }

private:
    using Keys = std::array<std::uint64_t, kInputs>;

    static constexpr std::size_t kWeightSetsPerSymbol = 2;
    static constexpr std::size_t kFirstWeights = 0;
    static constexpr std::size_t kSecondWeights = 1;
    static constexpr std::size_t kApmContextsPerSymbol = 256;

    // The marker of a nibble symbol and of a byte's first nibble; see
    // context_key() in context_table.hpp.
    static constexpr std::uint32_t kFirstNibble = 0;

    // What code_nibble() is followed by: nothing it can prefetch for, or
    // the second nibble of the same byte.
    enum class Then : bool { Done, SecondNibble };

    // Byte `significance` of `u`, counted from the least significant.
    [[nodiscard]] static constexpr std::uint32_t byte_of(std::uint64_t u,
                                                         int significance) noexcept {
        return static_cast<std::uint32_t>((u >> (8 * significance)) & 0xFF);
    }

    [[nodiscard]] static constexpr Keys keys(Symbol symbol, const Contexts& contexts,
                                             std::uint64_t prefix) noexcept {
        Keys table_keys{};
        table_keys[0] = mix(symbol, 0);
        table_keys[1] = mix(symbol, 1, prefix);
        for (std::size_t j = 0; j < kContextCount; ++j) {
            table_keys[2 + j] = mix(symbol, 2 + j, contexts[j], prefix);
        }
        return table_keys;
    }

    // Starts loading the six buckets a nibble with these keys and this
    // marker will select.
    void prefetch_nibble(const Keys& table_keys, std::uint32_t marker) const noexcept {
        for (std::size_t i = 0; i < kInputs; ++i) {
            tables_[i].prefetch((table_keys[i] << model::kMarkerBits) | marker);
        }
    }

    // Fetches the buckets of both nibbles of `value`, for an encoder, which
    // knows the byte before coding it.
    void prefetch_byte(Symbol symbol, const Contexts& contexts, std::uint64_t prefix,
                       std::uint32_t value) const noexcept {
        const Keys table_keys = keys(symbol, contexts, prefix);
        prefetch_nibble(table_keys, kFirstNibble);
        prefetch_nibble(table_keys, model::kNibbleDone + (value >> 4));
    }

    // Codes the four bits of `value`. `marker` says which nibble this is,
    // `partial` the bits so far after a leading 1. If `then` is SecondNibble,
    // it also fetches the second nibble's buckets: at once when encoding,
    // after three bits (two candidates) when decoding.
    template <codec::TwoWayCoder C>
    [[nodiscard]] std::uint32_t code_nibble(C& coder, Symbol symbol, const Keys& table_keys,
                                            std::uint32_t marker, std::uint32_t partial,
                                            std::size_t weights, std::uint32_t value,
                                            Then then) noexcept {
        assert(symbol < symbols_);
        // All six are asked for before any is searched, so that their loads
        // are under way together rather than one per search.
        prefetch_nibble(table_keys, marker);
        if (!C::kDecoding && then == Then::SecondNibble) {
            prefetch_nibble(table_keys, model::kNibbleDone + value);
        }
        for (std::size_t i = 0; i < kInputs; ++i) {
            tables_[i].select((table_keys[i] << model::kMarkerBits) | marker);
        }
        mixer_.select((kWeightSetsPerSymbol * symbol) + weights);
        const std::size_t apm_context = kApmContextsPerSymbol * symbol;

        std::uint32_t node = 1;
        for (int shift = 3; shift >= 0; --shift) {
            // The next bit refines in one of the two curves after this one's,
            // unless this is a byte's last bit.
            if (partial < kApmContextsPerSymbol / 2) {
                const std::size_t next = apm_context + (std::size_t{partial} * 2);
                apm_.prefetch(next);
                apm_.prefetch(next + 1);
            }
            model::Mixer<kInputs>::Stretched st{};
            for (std::size_t i = 0; i < kInputs; ++i) {
                st[i] = model::stretch(maps_[i].p12(tables_[i].state(node)));
            }
            const std::uint32_t mixed = mixer_.mix(st);
            const std::uint32_t refined = apm_.refine(model::stretch(mixed), apm_context + partial);
            const std::uint32_t p12 = (mixed + refined + 1) / 2;

            int bit = static_cast<int>((value >> shift) & 1);
            coder.code(bit, p12);

            mixer_.update(bit);  // from its own output, not the refined one
            apm_.update(bit);
            for (std::size_t i = 0; i < kInputs; ++i) {
                maps_[i].update(bit);
                tables_[i].update(node, bit);
            }
            node = (node * 2) + static_cast<std::uint32_t>(bit);
            partial = (partial * 2) + static_cast<std::uint32_t>(bit);
            if (C::kDecoding && then == Then::SecondNibble && shift == 1) {
                // Three bits are in: the nibble ends on node * 2 or
                // node * 2 + 1, and that is the second nibble's marker.
                prefetch_nibble(table_keys, node * 2);
                prefetch_nibble(table_keys, (node * 2) + 1);
            }
        }
        return node - model::kNibbleDone;
    }

    // A byte coded at one half per bit: eight bits, and nothing learned.
    template <codec::TwoWayCoder C>
    [[nodiscard]] static std::uint32_t unmodelled_byte(C& coder, std::uint32_t value) noexcept {
        std::uint32_t byte = 0;
        for (int shift = 7; shift >= 0; --shift) {
            int bit = static_cast<int>((value >> shift) & 1);
            coder.code(bit, model::kProbOne / 2);
            byte = (byte * 2) + static_cast<std::uint32_t>(bit);
        }
        return byte;
    }

    template <std::size_t... Index>
    [[nodiscard]] static std::array<model::HistoryTable, kInputs> make_tables(
        int slot_bits, std::index_sequence<Index...> /*inputs*/) {
        return {(static_cast<void>(Index), model::HistoryTable(slot_bits))...};
    }

    template <std::size_t... Index>
    [[nodiscard]] static std::array<model::ProbabilityMap, kInputs> make_maps(
        std::index_sequence<Index...> /*inputs*/) {
        return {(static_cast<void>(Index), model::make_state_map())...};
    }

    std::array<model::HistoryTable, kInputs> tables_;
    std::array<model::ProbabilityMap, kInputs> maps_;  // the state map of each table
    model::Mixer<kInputs> mixer_;
    model::Apm apm_;
    [[maybe_unused]] std::size_t symbols_;  // every id is below this; only asserts read it
    bool valid_ = true;
};

}  // namespace cpress::itch
