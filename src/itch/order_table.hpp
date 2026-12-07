// OrderTable: the live orders, found by reference number, and for each
// stock its live orders, newest first.
//
// An add message gives an order a 64-bit reference; later messages about it
// carry that reference and little else. Remembering the order means its
// stock, side, shares and price cost nothing, and the reference, nearly
// incompressible, can be coded as the order's place in its stock's list,
// which is usually small.
//
//   entry   32 bytes: reference, newer and older (entry indices), shares,
//           price, locate, side, in use
//   bucket  kWays = 8 entries, 256 bytes
//   table   2^order_bits entries; the bucket is the top bits of
//           reference * kHashMultiplier
//   add     the bucket's first free entry, else evict its smallest
//           reference, the oldest order
//
// The table is bounded: the decoder sizes it from a checked level in the
// archive (docs/style.md, Errors). An evicted order is coded in full if
// named again; nothing breaks.
//
// The lists are doubly linked through the table; entries never move. Each
// stock's newest order and count are kept here, since an eviction can
// belong to any stock.
//
// Invariant: a stock's list holds exactly its `live` live entries, whatever
// references a crafted archive gives.
//
// Memory: 2^order_bits * 32 bytes, plus 8 bytes per stock locate.
#pragma once

#include "itch/schema.hpp"
#include "model/context_table.hpp"
#include "model/table_allocator.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace cpress::itch {

// A live order. The first five members are the table's; the rest are what
// the messages said about the order.
struct Order {
    std::uint64_t reference;
    std::uint32_t newer;  // the next newer order of the same stock, or OrderTable::kNone
    std::uint32_t older;  // the next older, or kNone
    std::uint32_t shares;
    std::uint32_t price;
    std::uint16_t locate;
    std::uint8_t side;  // kBuy or kSell
    bool in_use;

    [[nodiscard]] bool operator==(const Order&) const noexcept = default;
};

inline constexpr std::uint8_t kBuy = 0;
inline constexpr std::uint8_t kSell = 1;

// For the benchmark: orders evicted by every compression this process has
// finished, so a table too small for its file shows. Process-wide; take
// differences. Defined in itch_codec.cpp.
[[nodiscard]] std::uint64_t evictions_recorded() noexcept;

class OrderTable {
public:
    static constexpr std::size_t kWays = 8;
    static constexpr std::uint32_t kNone = 0xFFFFFFFF;  // no order: the end of a list

    // At least two buckets, since a shift by 64 is undefined; and every
    // entry index is below kNone.
    static constexpr int kMinOrderBits = 4;
    static constexpr int kMaxOrderBits = 31;

    [[nodiscard]] static constexpr std::uint64_t memory_bytes(int order_bits) noexcept {
        return ((std::uint64_t{1} << order_bits) * sizeof(Order)) + (kLocates * sizeof(List));
    }

    // Allocates 2^order_bits entries, none in use. Throws std::bad_alloc if
    // there is no memory.
    explicit OrderTable(int order_bits)
        : bucket_shift_(64 - (order_bits - kWayBits)),
          entries_(std::size_t{1} << order_bits),
          lists_(kLocates) {
        assert(order_bits >= kMinOrderBits && order_bits <= kMaxOrderBits);
    }

    // The live order with this reference, or nullptr.
    [[nodiscard]] Order* find(std::uint64_t reference) noexcept {
        const std::size_t first = bucket_of(reference);
        for (std::size_t way = 0; way < kWays; ++way) {
            Order& order = entries_[first + way];
            if (order.in_use && order.reference == reference) return &order;
        }
        return nullptr;
    }

    // Adds an order as its stock's newest, removing any order already under
    // the same reference (the feed never reuses one, but other input can).
    void add(std::uint64_t reference, std::uint32_t shares, std::uint32_t price,
             std::uint16_t locate, std::uint8_t side) noexcept {
        if (Order* same = find(reference)) remove(*same);
        const std::size_t index = free_entry(bucket_of(reference));
        List& list = lists_[locate];
        entries_[index] = {.reference = reference,
                           .newer = kNone,
                           .older = list.newest,
                           .shares = shares,
                           .price = price,
                           .locate = locate,
                           .side = side,
                           .in_use = true};
        if (list.newest != kNone) entries_[list.newest].newer = static_cast<std::uint32_t>(index);
        list.newest = static_cast<std::uint32_t>(index);
        ++list.live;
    }

    // Removes a live order of this table from the table and from its
    // stock's list.
    void remove(Order& order) noexcept {
        assert(order.in_use);
        List& list = lists_[order.locate];
        if (order.newer != kNone) {
            entries_[order.newer].older = order.older;
        } else {
            list.newest = order.older;
        }
        if (order.older != kNone) entries_[order.older].newer = order.newer;
        --list.live;
        order.in_use = false;
    }

    // How many live orders the stock has.
    [[nodiscard]] std::uint32_t live(std::uint16_t locate) const noexcept {
        return lists_[locate].live;
    }

    // The order `place` steps from the stock's newest; place < live(locate).
    // The walk is `place` steps, which the invariant keeps on the list.
    [[nodiscard]] Order& at(std::uint16_t locate, std::uint32_t place) noexcept {
        assert(place < lists_[locate].live);
        std::uint32_t index = lists_[locate].newest;
        for (std::uint32_t step = 0; step < place; ++step) {
            assert(index != kNone);
            index = entries_[index].older;
        }
        assert(index != kNone);
        return entries_[index];
    }

    // Where place_of() found an order.
    struct Placed {
        std::uint32_t place;  // steps from the stock's newest, or the limit
        Order* order;         // the order at that place, or nullptr at the limit
    };

    // The place of `reference` among the stock's live orders and the order
    // there, if within `limit` of the newest; else `limit` and no order. At
    // most `limit` steps.
    [[nodiscard]] Placed place_of(std::uint16_t locate, std::uint64_t reference,
                                  std::uint32_t limit) noexcept {
        std::uint32_t index = lists_[locate].newest;
        for (std::uint32_t place = 0; place < limit && index != kNone; ++place) {
            if (entries_[index].reference == reference) return {place, &entries_[index]};
            index = entries_[index].older;
        }
        return {limit, nullptr};
    }

    // Orders removed to make room for another.
    [[nodiscard]] std::uint64_t evictions() const noexcept {
        return evictions_;
    }

    // The same orders in the same entries, and the same lists.
    [[nodiscard]] bool operator==(const OrderTable& other) const noexcept {
        return lists_ == other.lists_ && evictions_ == other.evictions_ &&
               std::ranges::equal(entries_, other.entries_, same_entry);
    }

    // For tests.
    [[nodiscard]] std::size_t entry_count() const noexcept {
        return entries_.size();
    }
    [[nodiscard]] std::size_t bucket_index(std::uint64_t reference) const noexcept {
        return bucket_of(reference) / kWays;
    }

private:
    // A stock's live orders.
    struct List {
        std::uint32_t newest = kNone;
        std::uint32_t live = 0;

        [[nodiscard]] bool operator==(const List&) const noexcept = default;
    };

    static constexpr int kWayBits = 3;
    static_assert(kWays == std::size_t{1} << kWayBits);
    static_assert(sizeof(Order) == 32, "eight entries are four cache lines");
    static_assert((sizeof(Order) * kWays) % model::kCacheLineBytes == 0);

    // An entry not in use may hold what its last order left behind, which
    // is not part of the table's state.
    [[nodiscard]] static bool same_entry(const Order& a, const Order& b) noexcept {
        return a.in_use == b.in_use && (!a.in_use || a == b);
    }

    // The index of the first entry of the reference's bucket. The 64-bit
    // product wraps; that is the hash.
    [[nodiscard]] std::size_t bucket_of(std::uint64_t reference) const noexcept {
        const std::uint64_t hash = reference * model::kHashMultiplier;
        return static_cast<std::size_t>(hash >> bucket_shift_) * kWays;
    }

    // An entry of the bucket that is not in use: the first one, or, if all
    // are in use, the one with the smallest reference, evicted.
    [[nodiscard]] std::size_t free_entry(std::size_t first) noexcept {
        std::size_t oldest = first;
        for (std::size_t way = 0; way < kWays; ++way) {
            const Order& order = entries_[first + way];
            if (!order.in_use) return first + way;
            if (order.reference < entries_[oldest].reference) oldest = first + way;
        }
        remove(entries_[oldest]);
        ++evictions_;
        return oldest;
    }

    int bucket_shift_;  // 64 - (order_bits - kWayBits), in [36, 63]
    model::TableArray<Order> entries_;
    std::vector<List> lists_;  // by stock locate
    std::uint64_t evictions_ = 0;
};

}  // namespace cpress::itch
