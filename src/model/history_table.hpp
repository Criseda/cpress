// HistoryTable: the bit histories of one context input: which state
// (state_table.hpp) the context is in at each bit of the next byte. The
// state map beside it says what each state predicts.
//
//   slot     16 bytes: byte 0 a check, bytes 1-15 the states of one nibble's
//            nodes (node 1 the first bit; node * 2 + bit the next)
//   bucket   kWays = 4 slots, one 64-byte cache line
//
// A key hashes to a bucket and an 8-bit check. A lookup takes the slot
// whose check matches; otherwise it clears the slot that has learned least
// (lowest node 1 count) and claims it. The check means two contexts on one
// slot notice each other 255 times in 256, instead of sharing noise.
// An empty slot has check 0; a context with check 0 adopts it harmlessly.
//
// Memory: 2^slot_bits * 16 bytes, cache-line aligned, on large pages where
// granted (table_allocator.hpp).
//
// Technique: the hash table of Matt Mahoney's lpaq1 (2007), which searches
// three slots where this searches four.
#pragma once

#include "model/context_table.hpp"
#include "model/prefetch.hpp"
#include "model/probability_map.hpp"
#include "model/state_table.hpp"
#include "model/table_allocator.hpp"

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>

namespace cpress::model {

namespace detail {

// The p22 a state's own counts suggest: (2 * n1 + 1) / (2 * (n0 + n1) + 2),
// rounded down; one half for state 0. Fits in 64 bits.
[[nodiscard]] constexpr std::uint32_t counts_p22(std::uint8_t state) noexcept {
    const std::uint64_t numerator = (2 * std::uint64_t{ones(state)}) + 1;
    const std::uint64_t denominator = (2 * std::uint64_t{zeros(state) + ones(state)}) + 2;
    return static_cast<std::uint32_t>((numerator << kP22Bits) / denominator);
}

[[nodiscard]] constexpr std::array<std::uint32_t, kStateCount> make_state_map_p22() noexcept {
    std::array<std::uint32_t, kStateCount> p22{};
    for (std::size_t state = 0; state < p22.size(); ++state) {
        p22[state] = counts_p22(static_cast<std::uint8_t>(state));
    }
    return p22;
}

}  // namespace detail

// Where a state map starts: each state at the estimate its counts suggest,
// with count 0, so the first update replaces most of the guess.
inline constexpr std::array<std::uint32_t, kStateCount> kStateMapInitialP22 =
    detail::make_state_map_p22();

// A state map: what each state predicts in one table, learned online.
[[nodiscard]] inline ProbabilityMap make_state_map() {
    return ProbabilityMap(kStateMapInitialP22);
}

class HistoryTable {
public:
    static constexpr std::size_t kSlotBytes = 16;
    static constexpr std::size_t kWays = 4;

    // At least two buckets: the hash keeps 64 - bucket_bits bits, and a
    // shift by 64 is undefined.
    static constexpr int kMinSlotBits = 3;
    static constexpr int kMaxSlotBits = 31;

    [[nodiscard]] static constexpr std::uint64_t memory_bytes(int slot_bits) noexcept {
        return (std::uint64_t{1} << slot_bits) * kSlotBytes;
    }

    // A key's place in the table: its bucket, and the check that identifies
    // it there.
    struct Location {
        std::size_t bucket;
        std::uint8_t check;
    };

    // Allocates 2^slot_bits empty slots and selects slot 0. Throws
    // std::bad_alloc if there is no memory.
    explicit HistoryTable(int slot_bits)
        : bucket_bits_(slot_bits - kWayBits), slots_(std::size_t{1} << slot_bits) {
        assert(slot_bits >= kMinSlotBits && slot_bits <= kMaxSlotBits);
    }

    // Where `key` belongs. The 64-bit product wraps; that is the hash. Its
    // top bucket_bits bits are the bucket and the next eight the check.
    [[nodiscard]] Location locate(std::uint64_t key) const noexcept {
        const std::uint64_t hash = key * kHashMultiplier;
        return {.bucket = static_cast<std::size_t>(hash >> (64 - bucket_bits_)),
                .check = static_cast<std::uint8_t>((hash >> (56 - bucket_bits_)) & 0xFF)};
    }

    // Chooses the slot that state() and update() use, until the next
    // select(): the key's own slot, or a cleared one. Called once per nibble.
    void select(std::uint64_t key) noexcept {
        const Location location = locate(key);
        const std::size_t first = location.bucket * kWays;
        const std::span<Slot, kWays> bucket(&slots_[first], kWays);
        selected_ = first + claim(bucket, location.check);
    }

    // The bucket a select(key) would search.
    [[nodiscard]] const void* bucket_address(std::uint64_t key) const noexcept {
        return &slots_[locate(key).bucket * kWays];
    }

    // Starts loading the bucket of `key` into the cache, for a select(key)
    // to come. A hint: it changes nothing in the table.
    void prefetch(std::uint64_t key) const noexcept {
        model::prefetch(bucket_address(key));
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

    // For tests.
    [[nodiscard]] std::size_t slot_count() const noexcept {
        return slots_.size();
    }
    [[nodiscard]] std::size_t selected_slot() const noexcept {
        return selected_;
    }
    [[nodiscard]] std::uint8_t selected_check() const noexcept {
        return slots_[selected_][kCheckByte];
    }
    [[nodiscard]] const void* slot_address(std::size_t slot) const noexcept {
        return &slots_[slot];
    }

private:
    // Byte 0 is the check; byte `node` is the state of that node.
    using Slot = std::array<std::uint8_t, kSlotBytes>;
    static constexpr std::size_t kCheckByte = 0;
    static constexpr int kWayBits = 2;
    static_assert(kWays == std::size_t{1} << kWayBits);
    static_assert(kSlotBytes == kNibbleDone, "the check, then one state per node");
    static_assert(sizeof(Slot) * kWays == kCacheLineBytes, "a bucket is one cache line");

    // The way of `bucket` that `check` owns, or else the one with the lowest
    // node 1 count (the first on a tie), cleared and given the check.
    [[nodiscard]] static std::size_t claim(std::span<Slot, kWays> bucket,
                                           std::uint8_t check) noexcept {
        for (std::size_t way = 0; way < kWays; ++way) {
            if (bucket[way][kCheckByte] == check) return way;
        }
        std::size_t least = 0;
        for (std::size_t way = 1; way < kWays; ++way) {
            if (priority(bucket[way]) < priority(bucket[least])) least = way;
        }
        bucket[least].fill(0);
        bucket[least][kCheckByte] = check;
        return least;
    }

    // How much a slot has learned: the total count of its node 1 state,
    // which moves on every visit.
    [[nodiscard]] static std::uint32_t priority(const Slot& slot) noexcept {
        const std::uint8_t first = slot[1];
        return zeros(first) + ones(first);
    }

    int bucket_bits_;  // slot_bits - kWayBits, in [1, 29]: the shifts above stay below 64
    TableArray<Slot> slots_;
    std::size_t selected_ = 0;  // the slot state() and update() use
};

}  // namespace cpress::model
