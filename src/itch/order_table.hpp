// OrderTable: the live orders, found by reference number, and for each
// stock its live orders, newest first.
//
// An add message gives an order a 64-bit reference; later messages about it
// carry that reference and little else. Remembering the order means its
// stock, side, shares and price cost nothing, and the reference, nearly
// incompressible, can be coded as the order's place in its stock's list,
// which is usually small.
//
//   entry   24 bytes: reference, block (an index), shares, price, locate,
//           side, in use
//   bucket  kWays = 8 entries, 192 bytes
//   table   2^order_bits entries; the bucket is the top bits of
//           reference * kHashMultiplier
//   add     the bucket's first free entry, else evict its smallest
//           reference, the oldest order
//
// The table is bounded: the decoder sizes it from a checked level in the
// archive (docs/style.md, Errors). An evicted order is coded in full if
// named again; nothing breaks.
//
// A stock's list is a chain of blocks, each up to kBlockOrders entry indices;
// entries never move. Finding a place passes over a block by its count, one
// step for up to 29 orders. In a list through the orders themselves every
// order was a step, and a cache miss: an archive of 1,330 bytes that named
// only far places took 93 s to decode.
//
// Invariants, whatever references a crafted archive gives:
//
//   lists   a stock's blocks hold exactly its `live` live entries, in the
//           order they were added, and each entry names its block
//   blocks  none is empty, and two neighbours hold more than kBlockOrders
//           between them, or they would be one. So blocks are at least half full
//           on average, however orders are removed: a walk is short, and a
//           fixed pool of blocks, block_count(), never runs out
//
// Memory: 2^order_bits * 24 bytes, 128 bytes a block, and 8 bytes per stock
// locate.
#pragma once

#include "itch/schema.hpp"
#include "model/context_table.hpp"
#include "model/table_allocator.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace cpress::itch {

// A live order. The reference, block and in_use are the table's; the rest is
// what the messages said about the order.
struct Order {
    std::uint64_t reference;
    std::uint32_t block;  // the block of its stock's list that holds it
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
    static constexpr std::uint32_t kNone = 0xFFFFFFFF;  // no block: the end of a list

    // How many orders a block holds: with its links and count, 128 bytes.
    static constexpr std::uint32_t kBlockOrders = 29;

    // At least two buckets, since a shift by 64 is undefined; and every
    // entry and block index is below kNone.
    static constexpr int kMinOrderBits = 4;
    static constexpr int kMaxOrderBits = 31;

    [[nodiscard]] static constexpr std::uint64_t memory_bytes(int order_bits) noexcept {
        return ((std::uint64_t{1} << order_bits) * sizeof(Order)) +
               (block_count(order_bits) * sizeof(Block)) + (kLocates * sizeof(List));
    }

    // The most blocks 2^order_bits orders can be in. Each two neighbours hold
    // at least kBlockOrders + 1, so a list of n orders is in at most
    // 1 + 2n / (kBlockOrders + 1), and there is a list for each stock at most.
    [[nodiscard]] static constexpr std::uint64_t block_count(int order_bits) noexcept {
        const std::uint64_t orders = std::uint64_t{1} << order_bits;
        return std::min<std::uint64_t>(orders, kLocates) + (2 * orders / (kBlockOrders + 1));
    }

    // Allocates 2^order_bits entries and their blocks, none in use. Throws
    // std::bad_alloc if there is no memory.
    explicit OrderTable(int order_bits)
        : bucket_shift_(64 - (order_bits - kWayBits)),
          entries_(std::size_t{1} << order_bits),
          blocks_(static_cast<std::size_t>(block_count(order_bits))),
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
        if (list.newest == kNone || blocks_[list.newest].count == kBlockOrders) {
            add_block(list);
        }
        Block& block = blocks_[list.newest];
        block.entries[block.count] = static_cast<std::uint32_t>(index);
        ++block.count;
        ++list.live;
        entries_[index] = {.reference = reference,
                           .block = list.newest,
                           .shares = shares,
                           .price = price,
                           .locate = locate,
                           .side = side,
                           .in_use = true};
    }

    // Removes a live order of this table from the table and from its
    // stock's list.
    void remove(Order& order) noexcept {
        assert(order.in_use);
        List& list = lists_[order.locate];
        Block& block = blocks_[order.block];
        const std::uint32_t position = position_of(order);
        std::copy(block.entries.begin() + position + 1, block.entries.begin() + block.count,
                  block.entries.begin() + position);
        --block.count;
        --list.live;
        order.in_use = false;
        restore_blocks(list, order.block);
    }

    // How many live orders the stock has.
    [[nodiscard]] std::uint32_t live(std::uint16_t locate) const noexcept {
        return lists_[locate].live;
    }

    // The order `place` places from the stock's newest; place < live(locate).
    // A step for each block before its own: see the invariant on blocks.
    [[nodiscard]] Order& at(std::uint16_t locate, std::uint32_t place) noexcept {
        assert(place < lists_[locate].live);
        const Block* block = &blocks_[lists_[locate].newest];
        while (place >= block->count) {
            place -= block->count;
            block = &blocks_[block->older];
        }
        return entries_[block->entries[block->count - 1 - place]];
    }

    // Where place_of() found an order.
    struct Placed {
        std::uint32_t place;  // places from the stock's newest, or the limit
        Order* order;         // the order at that place, or nullptr at the limit
    };

    // The place of `reference` among the stock's live orders and the order
    // there, if within `limit` of the newest; else `limit` and no order. The
    // steps at() takes to the same place, back from the order.
    [[nodiscard]] Placed place_of(std::uint16_t locate, std::uint64_t reference,
                                  std::uint32_t limit) noexcept {
        Order* order = find(reference);
        if (order == nullptr || order->locate != locate) return {limit, nullptr};
        const Block& own = blocks_[order->block];
        std::uint32_t place = own.count - 1 - position_of(*order);
        for (std::uint32_t i = own.newer; i != kNone && place < limit; i = blocks_[i].newer) {
            place += blocks_[i].count;
        }
        if (place >= limit) return {limit, nullptr};
        return {place, order};
    }

    // Orders removed to make room for another.
    [[nodiscard]] std::uint64_t evictions() const noexcept {
        return evictions_;
    }

    // The same orders in the same entries, and the same lists.
    [[nodiscard]] bool operator==(const OrderTable& other) const noexcept {
        return lists_ == other.lists_ && evictions_ == other.evictions_ &&
               std::ranges::equal(entries_, other.entries_, same_entry) &&
               std::ranges::equal(blocks_, other.blocks_, same_block);
    }

    // For tests.
    [[nodiscard]] std::size_t entry_count() const noexcept {
        return entries_.size();
    }
    [[nodiscard]] std::size_t bucket_index(std::uint64_t reference) const noexcept {
        return bucket_of(reference) / kWays;
    }
    // How many blocks a stock's list is in: the most steps a walk can take.
    [[nodiscard]] std::uint32_t blocks_of(std::uint16_t locate) const noexcept {
        std::uint32_t count = 0;
        for (std::uint32_t i = lists_[locate].newest; i != kNone; i = blocks_[i].older) ++count;
        return count;
    }

private:
    // Some of a stock's live orders, by entry index, oldest first. A block
    // not in use has a count of 0, and `older` is the next such block.
    struct Block {
        std::uint32_t newer;  // the stock's next newer block, or kNone
        std::uint32_t older;  // the next older, or kNone
        std::uint32_t count;
        std::array<std::uint32_t, kBlockOrders> entries;
    };

    // A stock's live orders.
    struct List {
        std::uint32_t newest = kNone;  // a block
        std::uint32_t live = 0;

        [[nodiscard]] bool operator==(const List&) const noexcept = default;
    };

    static constexpr int kWayBits = 3;
    static_assert(kWays == std::size_t{1} << kWayBits);
    static_assert(sizeof(Order) == 24, "eight entries are three cache lines");
    static_assert(sizeof(Block) == 2 * model::kCacheLineBytes);
    static_assert((sizeof(Order) * kWays) % model::kCacheLineBytes == 0);

    // An entry not in use may hold what its last order left behind, which
    // is not part of the table's state.
    [[nodiscard]] static bool same_entry(const Order& a, const Order& b) noexcept {
        return a.in_use == b.in_use && (!a.in_use || a == b);
    }

    // The same for a block and what lies past its count.
    [[nodiscard]] static bool same_block(const Block& a, const Block& b) noexcept {
        if (a.count != b.count) return false;
        return a.count == 0 ||
               (a.newer == b.newer && a.older == b.older &&
                std::equal(a.entries.begin(), a.entries.begin() + a.count, b.entries.begin()));
    }

    // Where a live order is in its block.
    [[nodiscard]] std::uint32_t position_of(const Order& order) const noexcept {
        const Block& block = blocks_[order.block];
        const auto index = static_cast<std::uint32_t>(&order - entries_.data());
        const auto* const found =
            std::find(block.entries.data(), block.entries.data() + block.count, index);
        assert(found != block.entries.data() + block.count);
        return static_cast<std::uint32_t>(found - block.entries.data());
    }

    // Gives the list an empty block as its newest, which the caller fills.
    void add_block(List& list) noexcept {
        std::uint32_t index = free_block_;
        if (index != kNone) {
            free_block_ = blocks_[index].older;
        } else {
            index = blocks_used_++;
        }
        blocks_[index].newer = kNone;
        blocks_[index].older = list.newest;
        if (list.newest != kNone) blocks_[list.newest].newer = index;
        list.newest = index;
    }

    // Takes a block with no orders out of its list.
    void drop_block(List& list, std::uint32_t index) noexcept {
        Block& block = blocks_[index];
        assert(block.count == 0);
        if (block.newer != kNone) {
            blocks_[block.newer].older = block.older;
        } else {
            list.newest = block.older;
        }
        if (block.older != kNone) blocks_[block.older].newer = block.newer;
        block.older = free_block_;
        free_block_ = index;
    }

    // The invariant on blocks, after one order has left block `index`. One
    // step is enough: a block dropped had full neighbours, and one merged is
    // full.
    void restore_blocks(List& list, std::uint32_t index) noexcept {
        const Block& block = blocks_[index];
        if (block.count == 0) {
            drop_block(list, index);
        } else if (fit_in_one(index, block.newer)) {
            merge(list, index, block.newer);
        } else if (fit_in_one(block.older, index)) {
            merge(list, block.older, index);
        }
    }

    [[nodiscard]] bool fit_in_one(std::uint32_t older, std::uint32_t newer) const noexcept {
        return older != kNone && newer != kNone &&
               blocks_[older].count + blocks_[newer].count <= kBlockOrders;
    }

    // Moves the orders of a block into the next older one, which has room.
    // The room came from as many removals, so this is a step or so for each.
    void merge(List& list, std::uint32_t older, std::uint32_t newer) noexcept {
        Block& to = blocks_[older];
        Block& from = blocks_[newer];
        for (std::uint32_t i = 0; i < from.count; ++i) {
            entries_[from.entries[i]].block = older;
            to.entries[to.count + i] = from.entries[i];
        }
        to.count += from.count;
        from.count = 0;
        drop_block(list, newer);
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
    model::TableArray<Block> blocks_;
    std::uint32_t blocks_used_ = 0;     // blocks ever used: those after are new
    std::uint32_t free_block_ = kNone;  // the first of those used and freed
    std::vector<List> lists_;           // by stock locate
    std::uint64_t evictions_ = 0;
};

}  // namespace cpress::itch
