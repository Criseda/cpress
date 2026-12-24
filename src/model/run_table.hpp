// RunTable: the bit histories of codecs 9 and 10, as HistoryTable keeps them, except
// that a context that has only ever gone one way is kept in a 30-bit run
// entry instead of a 16-byte slot.
//
// Why: most contexts in a large table are seen a few times, followed by the
// same byte each time. Such a slot is fixed by its count (state_table.hpp),
// so check, byte and count give back exactly the states a slot would hold,
// and a full table keeps about twice as many contexts.
//
// Layout: 64-byte lines of kWays 16-byte ways. Byte 0 tells them apart:
//   slot   byte 0 the check (never 0), bytes 1-15 one nibble's states
//   group  byte 0 is 0; four run entries:
//            bytes 1-8    four 16-bit keys: 14-bit check, byte run, live
//            bytes 9-12   four values: a byte, or a nibble
//            bytes 13-15  four 6-bit counts
// A key's slot and runs share its line, so a lookup reads one cache line.
//
// A new context starts as a run of its first byte. When it leaves the path,
// the nibble that left gets a slot, and the other nibble of a byte run, if
// it kept to the path, stays a nibble run. A selected run is unpacked into
// a scratch slot in the last line, so the per-bit loop is HistoryTable's;
// the next select() settles it.
//
// Eviction: a way is worth node 1's count for a slot, or its group's counts
// summed. A new slot takes the cheapest way. A new entry takes the weakest
// entry, or turns the weakest slot into a group if that slot is worth less
// than kSlotToGroup times the weakest count.
//
// Memory: the bytes it is given, any whole number of lines (table_allocator.hpp).
//
// Technique: lpaq1's hash table, as HistoryTable; runs are paq8's run model
// in spirit, but here a run stands in for the slot exactly.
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

// ---- Four 16-bit lanes in one 64-bit word. ----
// An optimisation: find() compares a group's four keys with one load
// instead of entry by entry. tests/run_table_test.cpp checks each helper
// against the plain loop it stands for.
inline constexpr int kLaneBits = 16;
inline constexpr std::uint64_t kLanes = 0x0001'0001'0001'0001;  // 1 in each lane
inline constexpr std::uint64_t kLaneTops = 0x8000 * kLanes;     // the top bit of each lane

// Which lanes of `x` are 0: the top bit of each such lane, and no other bit.
// Plainly, for each lane k, bit 16k + 15 = (lane k == 0). Without a loop:
// (x & kLow) + kLow sets a lane's top bit unless its low 15 bits are all 0,
// `| x` adds its own top bit; inverting leaves the zero lanes' top bits.
[[nodiscard]] constexpr std::uint64_t zero_lanes(std::uint64_t x) noexcept {
    constexpr std::uint64_t kLow = ~kLaneTops;  // 0x7FFF in each lane
    return ~(((x & kLow) + kLow) | x) & kLaneTops;
}

// The lanes' top bits, gathered into bits 0 to 3, lane k's into bit k.
// Plainly, ((tops >> 15) & 1) | ((tops >> 30) & 2) | ((tops >> 45) & 4) |
// ((tops >> 60) & 8). One multiply moves each to bit 45 + k; no two copies
// meet, so nothing carries.
[[nodiscard]] constexpr std::uint32_t lane_bits(std::uint64_t tops) noexcept {
    constexpr std::uint64_t kGather =
        1 + (std::uint64_t{1} << 15) + (std::uint64_t{1} << 30) + (std::uint64_t{1} << 45);
    return static_cast<std::uint32_t>(((tops >> 15) * kGather) >> 45) & 0xF;
}

// The lowest lane with a bit set in `bits`, which is not 0.
[[nodiscard]] constexpr std::size_t first_lane(std::uint64_t bits) noexcept {
    assert(bits != 0);
    return static_cast<std::size_t>(std::countr_zero(bits)) / kLaneBits;
}

// `x` with its eight bytes in the opposite order: std::byteswap, from C++23.
[[nodiscard]] constexpr std::uint64_t reverse_bytes(std::uint64_t x) noexcept {
    std::uint64_t reversed = 0;
    for (int i = 0; i < 8; ++i) reversed = (reversed << 8) | ((x >> (8 * i)) & 0xFF);
    return reversed;
}

static_assert(lane_bits(zero_lanes(0x0000'1234'0000'8000)) == 0b1010);
static_assert(lane_bits(zero_lanes(0x0000'0000'0000'0000)) == 0b1111);
static_assert(lane_bits(zero_lanes(0xFFFF'8000'0001'7FFF)) == 0);
static_assert(first_lane(0x8000'0000'0000'0000) == 3 && first_lane(0x0000'0000'0001'8000) == 0);
static_assert(reverse_bytes(0x0102'0304'0506'0708) == 0x0807'0605'0403'0201);

class RunTable {
public:
    static constexpr std::size_t kSlotBytes = 16;
    static constexpr std::size_t kWays = 4;
    static constexpr std::size_t kLineBytes = kSlotBytes * kWays;
    static constexpr std::size_t kGroupEntries = 4;
    // A slot becomes a group if worth less than this times the weakest count.
    static constexpr std::uint32_t kSlotToGroup = 3;

    // Two lines at least: one a key can reach and the scratch line.
    static constexpr std::uint64_t kMinBytes = 2 * kLineBytes;

    [[nodiscard]] static constexpr std::uint64_t memory_bytes(std::uint64_t bytes) noexcept {
        return bytes;
    }

    // Allocates `bytes` of empty lines: at least kMinBytes, fewer than 2^32
    // lines. Throws std::bad_alloc if there is no memory.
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
            pending_count_ = 0;  // for run_count()
            return;
        }
        if (found.entries == 0) {
            const std::size_t entry = claim_entry(location, kNone);
            put_entry(entry, {.check = location.entry_check, .byte_run = first_nibble});
            select_new_run(entry, location.entry_check, first_nibble);
            return;
        }
        const std::size_t entry =
            (location.line * kWays * kGroupEntries) + first_set(found.entries);
        select_run(entry, first_nibble);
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

    // How often the selected run has been seen before: 0 for a slot or a new
    // run. Its path is the nodes whose state is not 0.
    //
    // For speed, no branch: select() zeroes pending_count_ when it picks a
    // slot. Plainly: pending_ != Pending::None ? pending_count_ : 0.
    [[nodiscard]] std::uint32_t run_count() const noexcept {
        assert(pending_ != Pending::None || pending_count_ == 0);
        return pending_count_;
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
    // In each lane of a group's keys: the bits find() compares, the check
    // and the live bit; and the live bit alone.
    static constexpr std::uint64_t kKeyLanes = (kLiveBit | kEntryCheckMask) * kLanes;
    static constexpr std::uint64_t kLiveLanes = kLiveBit * kLanes;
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

        friend bool operator==(const Run&, const Run&) = default;
    };

    // What the selected scratch slot stands for, until settle().
    enum class Pending : std::uint8_t {
        None,        // a slot of the table is selected
        ByteFirst,   // the first nibble of a byte run
        ByteSecond,  // the second nibble of a byte run
        Nibble,      // a nibble run
    };

    // A key's place: its line, and its checks as a slot (never 0) and as an
    // entry, from other bits of the hash than the line's.
    struct Location {
        std::size_t line;
        std::uint32_t slot_check;
        std::uint32_t entry_check;
    };

    // The line is (top 32 bits of the hash * lines_) >> 32: as even as
    // hash % lines_, without the division.
    [[nodiscard]] Location locate(std::uint64_t key) const noexcept {
        const std::uint64_t hash = key * kHashMultiplier;
        const std::uint32_t check = static_cast<std::uint32_t>(hash >> 24) & 0xFF;
        return {.line = static_cast<std::size_t>(((hash >> 32) * lines_) >> 32),
                .slot_check = check == 0 ? 1 : check,
                .entry_check = static_cast<std::uint32_t>(hash >> 8) & kEntryCheckMask};
    }

    // Where find() found a key in its line, as bits.
    struct Found {
        std::uint32_t slot_ways = 0;  // bit i: way i of the line is the key's slot
        std::uint32_t entries = 0;    // bit i * kGroupEntries + k: entry k of way i is its run
    };

    // Searches the key's line. Plainly: a way whose check byte is the slot
    // check is the key's slot; in a group, a live entry with the entry check
    // is the key's run. For speed, a group's four entries are compared at
    // once (live_matches()).
    [[nodiscard]] Found find(const Location& location) const noexcept {
        Found found;
        const std::uint64_t wanted = (location.entry_check | kLiveBit) * kLanes;
        for (std::size_t i = 0; i < kWays; ++i) {
            const std::size_t way = (location.line * kWays) + i;
            const std::uint32_t check = slots_[way][kCheckByte];
            found.slot_ways |= static_cast<std::uint32_t>(check == location.slot_check) << i;
            found.entries |= live_matches(way, check, wanted) << (i * kGroupEntries);
        }
        return found;
    }

    // One bit per entry of `way`: set where it is live with the entry check.
    // `wanted` is that check with the live bit in every lane. 0 for a slot.
    [[nodiscard]] std::uint32_t live_matches(std::size_t way, std::uint32_t check,
                                             std::uint64_t wanted) const noexcept {
        // All ones if the way is a group, else 0: a mask in place of a branch.
        const std::uint64_t if_group = std::uint64_t{0} - static_cast<std::uint64_t>(check == 0);
        // A lane is 0 where its key, without the byte-run bit, is the one wanted.
        const std::uint64_t differences = (group_keys(way) & kKeyLanes) ^ wanted;
        return lane_bits(zero_lanes(differences) & if_group);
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

    // A group's four keys, entry k's in lane k, on any machine: put_entry()
    // stores each key low byte first.
    [[nodiscard]] std::uint64_t group_keys(std::size_t way) const noexcept {
        std::uint64_t keys = 0;
        std::memcpy(&keys, &slots_[way][kKeysAt], sizeof keys);  // one load
        if constexpr (std::endian::native == std::endian::big) keys = reverse_bytes(keys);
        return keys;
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
        put_count(index, run.count);
    }

    // Sets an entry's count and nothing else: whether it is live is in its
    // key, so a count that is 0 or stops being 0 needs put_entry().
    void put_count(std::size_t index, std::uint32_t count) noexcept {
        assert(count <= kRunCap);
        const std::size_t way = index / kGroupEntries;
        const std::uint32_t shift = kCountBits * static_cast<std::uint32_t>(index % kGroupEntries);
        const std::uint32_t counts =
            (group_counts(way) & ~(kCountMask << shift)) | (count << shift);
        Slot& slot = slots_[way];
        slot[kCountsAt] = static_cast<std::uint8_t>(counts);
        slot[kCountsAt + 1] = static_cast<std::uint8_t>(counts >> 8);
        slot[kCountsAt + 2] = static_cast<std::uint8_t>(counts >> 16);
    }

    // ---- Choosing a run, and settling it. ----

    // Selects the run in `entry` for a nibble that is a byte's first if
    // `first_nibble`.
    void select_run(std::size_t entry, bool first_nibble) noexcept {
        const Run run = get_entry(entry);
        const bool byte_run = first_nibble && run.byte_run;
        pending_run_ = run;
        pending_entry_ = entry;
        pending_count_ = run.count;
        pending_nibble_ = byte_run ? (run.value >> 4) : (run.value & 0xF);
        pending_ = byte_run ? Pending::ByteFirst : Pending::Nibble;
        unpack(pending_nibble_, pending_count_);
    }

    // Selects the new run just put in `entry`, every state 0. For speed:
    // select_run() would read back what was just written.
    void select_new_run(std::size_t entry, std::uint32_t check, bool first_nibble) noexcept {
        pending_run_ = {.check = check, .byte_run = first_nibble};
        pending_entry_ = entry;
        pending_count_ = 0;
        pending_nibble_ = 0;
        pending_ = first_nibble ? Pending::ByteFirst : Pending::Nibble;
        slots_[scratch()].fill(0);
    }

    // The second nibble of a byte run whose first kept to its path: the same
    // entry, unchanged since select() read it.
    void select_second_nibble_of_byte_run() noexcept {
        assert(get_entry(pending_entry_) == pending_run_);
        pending_count_ = pending_run_.count;
        pending_nibble_ = pending_run_.value & 0xF;
        pending_ = Pending::ByteSecond;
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

    // The nibble a new run's scratch slot was coded with: each node on its
    // path has seen one bit, others none.
    //
    // For speed, a node's state is compared with the state one 1 makes,
    // which needs no table lookup. Plainly: node * 2 + (ones(slot[node]) != 0).
    [[nodiscard]] std::uint32_t coded_nibble() const noexcept {
        constexpr std::uint8_t kAfterZero = kRunStates.state[1][0];
        constexpr std::uint8_t kAfterOne = kRunStates.state[1][1];
        static_assert(ones(0) == 0 && ones(kAfterZero) == 0 && ones(kAfterOne) != 0);
        const Slot& slot = slots_[scratch()];
        std::uint32_t node = 1;
        for (int depth = 0; depth < 4; ++depth) {
            assert(slot[node] == 0 || slot[node] == kAfterZero || slot[node] == kAfterOne);
            node = (node * 2) + (slot[node] == kAfterOne ? 1U : 0U);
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

    // Ends the nibble the scratch slot stood for, if any. Only update()
    // writes between selects, and only to the scratch slot, so the run's
    // entry is as select() read it.
    void settle() noexcept {
        const Pending pending = pending_;
        pending_ = Pending::None;
        if (pending == Pending::None) return;
        const Run& run = pending_run_;
        assert(get_entry(pending_entry_) == run);
        if (pending_count_ == 0) {
            settle_new(pending);
        } else if (kept_path(pending_nibble_, pending_count_)) {
            settle_kept(pending);
        } else {
            promote(pending, run);
        }
    }

    // A run seen for the first time: its entry learns what was coded.
    void settle_new(Pending pending) noexcept {
        const std::uint32_t coded = coded_nibble();
        switch (pending) {
            case Pending::ByteFirst:
                first_nibble_ = coded;
                byte_continues_ = true;
                return;
            case Pending::ByteSecond:
                put_entry(pending_entry_, {.check = pending_run_.check,
                                           .value = (first_nibble_ << 4) | coded,
                                           .count = 1,
                                           .byte_run = true});
                return;
            case Pending::Nibble:
                put_entry(pending_entry_,
                          {.check = pending_run_.check, .value = coded, .count = 1});
                return;
            case Pending::None:
                return;
        }
    }

    // A run seen again, on its path: its count goes up, once per byte for a
    // byte run. For speed, only the count is written.
    void settle_kept(Pending pending) noexcept {
        if (pending == Pending::ByteFirst) {
            first_nibble_ = pending_nibble_;
            byte_continues_ = true;
            return;
        }
        put_count(pending_entry_, std::min(pending_count_ + 1, kRunCap));
    }

    // A run that left its path: the nibble that left gets a slot, holding
    // the scratch slot's states, and what kept to the path stays a run.
    void promote(Pending pending, const Run& run) noexcept {
        switch (pending) {
            case Pending::Nibble:
                put_entry(pending_entry_, {});
                store_scratch(key_);
                return;
            case Pending::ByteFirst:
                put_entry(pending_entry_, {});
                store_scratch(first_nibble_key_);
                store_nibble_run(first_nibble_key_ | (kNibbleDone + pending_nibble_),
                                 run.value & 0xF, pending_count_);
                return;
            case Pending::ByteSecond:
                put_entry(pending_entry_, {.check = pending_run_.check,
                                           .value = first_nibble_,
                                           .count = std::min(pending_count_ + 1, kRunCap)});
                store_scratch(key_);
                return;
            case Pending::None:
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

    // Keeps `nibble`, seen `count` times, as the nibble run of `key`.
    void store_nibble_run(std::uint64_t key, std::uint32_t nibble, std::uint32_t count) noexcept {
        const Location location = locate(key);
        const std::size_t entry = claim_entry(location, find_entry(location));
        put_entry(entry, {.check = location.entry_check, .value = nibble, .count = count});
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

    // The entry for a key at `location`, for the caller to fill: its own live
    // entry `own`, else the first empty one, else the weakest, unless a slot
    // is worth less than kSlotToGroup times that count (or there is no
    // group): then the weakest slot becomes an empty group.
    [[nodiscard]] std::size_t claim_entry(const Location& location, std::size_t own) noexcept {
        if (own != kNone) return own;
        const std::size_t first = location.line * kWays;
        const std::size_t empty = first_empty_entry(first);
        if (empty != kNone) return empty;

        const Weakest weakest = weakest_of_line(first);
        assert(weakest.entry != kNone || weakest.slot != kNone);
        assert(weakest.entry == kNone || weakest.count > 0);  // all live
        const bool make_group = weakest.entry == kNone ||
                                (weakest.slot != kNone &&
                                 priority(slots_[weakest.slot]) < kSlotToGroup * weakest.count);
        if (!make_group) return weakest.entry;
        slots_[weakest.slot].fill(0);  // an empty group
        return weakest.slot * kGroupEntries;
    }

    // The first entry of the line whose count is 0, or kNone. An entry is
    // live exactly while its count is not 0, so the live bits answer at once.
    [[nodiscard]] std::size_t first_empty_entry(std::size_t first) const noexcept {
        for (std::size_t way = first; way < first + kWays; ++way) {
            if (!is_group(way)) continue;
            const std::uint64_t empty = ~group_keys(way) & kLiveLanes;  // a top bit per empty entry
            if (empty != 0) return (way * kGroupEntries) + first_lane(empty);
        }
        return kNone;
    }

    // The line's entry of lowest count and its slot of lowest priority(),
    // the first of each on a tie, or kNone where it has none.
    struct Weakest {
        std::size_t entry = kNone;
        std::uint32_t count = 0;  // the entry's
        std::size_t slot = kNone;
    };

    [[nodiscard]] Weakest weakest_of_line(std::size_t first) const noexcept {
        Weakest weakest;
        for (std::size_t way = first; way < first + kWays; ++way) {
            if (!is_group(way)) {
                if (weakest.slot == kNone ||
                    priority(slots_[way]) < priority(slots_[weakest.slot])) {
                    weakest.slot = way;
                }
                continue;
            }
            const std::uint32_t counts = group_counts(way);
            for (std::size_t k = 0; k < kGroupEntries; ++k) {
                const std::uint32_t count = count_of(counts, k);
                if (weakest.entry == kNone || count < weakest.count) {
                    weakest.entry = (way * kGroupEntries) + k;
                    weakest.count = count;
                }
            }
        }
        return weakest;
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
    Pending pending_ = Pending::None;
    Run pending_run_;  // its entry, as select() read or wrote it
    std::size_t pending_entry_ = 0;
    std::uint32_t pending_count_ = 0;     // the times its nibble was seen before
    std::uint32_t pending_nibble_ = 0;    // the nibble its path is
    bool byte_continues_ = false;         // a byte run's first nibble settled, its second is next
    std::uint32_t first_nibble_ = 0;      // that first nibble
    std::uint64_t key_ = 0;               // the key selected
    std::uint64_t first_nibble_key_ = 0;  // the key of the byte's first nibble
};

}  // namespace cpress::model
