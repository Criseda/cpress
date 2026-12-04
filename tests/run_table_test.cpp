// RunTable tests: a context predicts from its run exactly what it would from
// a slot, through every kind of promotion and up to the count cap; a run is
// counted; a well-trained slot outlives a flood of new contexts; a lookup
// and its prefetch read one line, inside the table; and the helpers that
// search a group's four keys at once give what the loops they replace give.
#include "check.hpp"

#include "model/context_table.hpp"
#include "model/history_table.hpp"
#include "model/run_table.hpp"
#include "model/state_table.hpp"
#include "model/table_allocator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>

namespace cpress::test {
namespace {

using model::HistoryTable;
using model::kNibbleDone;
using model::RunTable;

constexpr int kOrder = 3;  // any order: keys are made as an order-3 table's
constexpr std::uint64_t kAllOnes = std::numeric_limits<std::uint64_t>::max();

// A RunTable and a HistoryTable large enough that, for the few contexts a
// test gives them, no context loses its states to another: the reference.
struct Pair {
    RunTable runs{std::uint64_t{16} << 20};
    HistoryTable slots{20};
    bool same = true;  // whether every state read so far agreed
};

// Selects `key` in both, and compares every node.
void select(Pair& pair, std::uint64_t key) {
    pair.runs.select(key);
    pair.slots.select(key);
    for (std::uint32_t node = 1; node < kNibbleDone; ++node) {
        pair.same = pair.same && pair.runs.state(node) == pair.slots.state(node);
    }
}

// Codes one nibble's four bits, most significant first.
void code_nibble(Pair& pair, std::uint32_t nibble) {
    std::uint32_t node = 1;
    for (int depth = 0; depth < 4; ++depth) {
        const int bit = static_cast<int>((nibble >> (3 - depth)) & 1);
        pair.same = pair.same && pair.runs.state(node) == pair.slots.state(node);
        pair.runs.update(node, bit);
        pair.slots.update(node, bit);
        node = (node * 2) + static_cast<std::uint32_t>(bit);
    }
}

// Codes `byte` in `context` as a model does: the first nibble's key, then
// the second's, which names the first nibble.
void code_byte(Pair& pair, std::uint64_t context, std::uint32_t byte) {
    select(pair, model::context_key(context, kOrder, 0));
    code_nibble(pair, byte >> 4);
    select(pair, model::context_key(context, kOrder, kNibbleDone + (byte >> 4)));
    code_nibble(pair, byte & 0xF);
}

// Every kind of run and promotion, and a count past the cap: a context
// that keeps to one byte; one whose second nibble leaves its path, and one
// whose first does, each then going back; and a run of more than kRunCap.
// Every state agrees with the slots' at every bit.
void test_runs_predict_what_slots_would() {
    Pair pair;
    for (int i = 0; i < 5; ++i) code_byte(pair, 1, 0x41);
    for (int i = 0; i < 3; ++i) code_byte(pair, 2, 0x41);
    code_byte(pair, 2, 0x42);  // the second nibble leaves the path
    for (int i = 0; i < 3; ++i) code_byte(pair, 2, 0x41);
    for (int i = 0; i < 3; ++i) code_byte(pair, 3, 0x41);
    code_byte(pair, 3, 0x51);  // the first nibble leaves the path
    for (int i = 0; i < 3; ++i) code_byte(pair, 3, 0x41);
    for (std::uint32_t i = 0; i < model::kRunCap + 10; ++i) code_byte(pair, 4, 0x20);
    code_byte(pair, 4, 0x21);
    CHECK(pair.same);
}

// The same, with random bytes from a few contexts, most of them predictable:
// each context's byte is its favourite three times in four.
void test_random_contexts_predict_what_slots_would() {
    // NOLINTNEXTLINE(bugprone-random-generator-seed): a fixed seed keeps the test reproducible.
    std::mt19937_64 rng(13);
    Pair pair;
    constexpr std::uint64_t kContexts = 64;
    for (int i = 0; i < 20'000; ++i) {
        const std::uint64_t context = rng() % kContexts;
        const auto favourite = static_cast<std::uint32_t>((context * 37) & 0xFF);
        const auto byte = (rng() % 4 != 0) ? favourite : static_cast<std::uint32_t>(rng() & 0xFF);
        code_byte(pair, context, byte);
    }
    CHECK(pair.same);
}

// A context seen once is a run of count 1 when it is seen again, and of no
// count the first time; once it has branched, its first nibble is a slot.
void test_a_run_is_known() {
    Pair pair;
    const std::uint64_t first = model::context_key(5, kOrder, 0);
    pair.runs.select(first);
    CHECK(pair.runs.run_count() == 0);
    code_nibble(pair, 0x4);
    select(pair, model::context_key(5, kOrder, kNibbleDone + 0x4));
    code_nibble(pair, 0x1);

    pair.runs.select(first);
    CHECK(pair.runs.run_count() == 1);
    CHECK(pair.runs.selected_scratch());
    code_nibble(pair, 0x6);  // leaves the path
    select(pair, model::context_key(5, kOrder, kNibbleDone + 0x6));
    code_nibble(pair, 0x1);

    pair.runs.select(first);
    CHECK(pair.runs.run_count() == 0);
    CHECK(!pair.runs.selected_scratch());
}

// Codes `byte` in `context` in a RunTable alone.
void code_byte(RunTable& table, std::uint64_t context, std::uint32_t byte) {
    for (const std::uint32_t marker : {0U, kNibbleDone + (byte >> 4)}) {
        table.select(model::context_key(context, kOrder, marker));
        const std::uint32_t nibble = marker == 0 ? byte >> 4 : byte & 0xF;
        std::uint32_t node = 1;
        for (int depth = 0; depth < 4; ++depth) {
            const int bit = static_cast<int>((nibble >> (3 - depth)) & 1);
            table.update(node, bit);
            node = (node * 2) + static_cast<std::uint32_t>(bit);
        }
    }
}

// In a table of one line, a context whose first nibble has a slot that has
// learned far more than any new run keeps it, states intact, while a
// thousand new contexts, each seen once, come and go as runs of count 1:
// a slot gives way to a group only when it is worth less than
// kSlotToGroup times the weakest count, and to a slot only when it is worth
// less than a group's counts summed, kGroupEntries at most here.
void test_a_trained_slot_outlives_new_runs() {
    RunTable table(RunTable::kMinBytes);
    CHECK(table.line_count() == 1);
    constexpr std::uint64_t kTrained = 7;
    for (int i = 0; i < 10; ++i) code_byte(table, kTrained, 0x00);
    code_byte(table, kTrained, 0xF0);  // the first nibble gets a slot
    for (int i = 0; i < 30; ++i) code_byte(table, kTrained, 0x00);

    table.select(model::context_key(kTrained, kOrder, 0));
    CHECK(!table.selected_scratch());
    const std::uint8_t trained = table.state(1);
    const std::uint32_t learned = model::zeros(trained) + model::ones(trained);
    CHECK(learned > std::max<std::size_t>(RunTable::kSlotToGroup, RunTable::kGroupEntries));

    for (std::uint64_t context = 1000; context < 2000; ++context) code_byte(table, context, 0x33);
    table.select(model::context_key(kTrained, kOrder, 0));
    CHECK(!table.selected_scratch());
    CHECK(table.state(1) == trained);
}

// Every key, including 0 and all ones, selects inside its line: the line
// prefetch() fetches, a cache line inside the table. In the smallest table
// and in one whose line count is not a power of two.
void test_a_lookup_reads_its_line() {
    // NOLINTNEXTLINE(bugprone-random-generator-seed): a fixed seed keeps the test reproducible.
    std::mt19937_64 rng(17);
    for (const std::uint64_t bytes : {RunTable::kMinBytes, (std::uint64_t{3} << 20) + 320}) {
        RunTable table(bytes);
        CHECK(table.line_count() == (bytes / RunTable::kLineBytes) - 1);
        CHECK(RunTable::memory_bytes(bytes) == bytes);
        bool inside = true;
        const auto check_key = [&](std::uint64_t key) {
            key &= ~std::uint64_t{0x1F};  // a first nibble's key: no byte run is pending
            table.select(key);
            const auto* line = static_cast<const std::uint8_t*>(table.line_address(key));
            const auto* slot = static_cast<const std::uint8_t*>(table.selected_address());
            inside = inside && is_aligned(line, model::kCacheLineBytes);
            inside = inside && (table.selected_scratch() ||
                                (slot >= line && slot < line + RunTable::kLineBytes));
            table.select(key | kNibbleDone);  // its second nibble, nibble 0
        };
        check_key(0);
        check_key(1);
        check_key(kAllOnes);
        for (int i = 0; i < 10'000; ++i) check_key(rng());
        CHECK(inside);
    }
}

// The lane helpers give what the plain loops in their comments give, for
// every word made of lanes at the edges (0, 1, the top bit, all ones and
// their neighbours) and for random words.
void test_lane_helpers_match_plain_loops() {
    const auto lane = [](std::uint64_t word, std::size_t k) {
        return (word >> (k * model::kLaneBits)) & 0xFFFF;
    };
    const auto check_word = [&](std::uint64_t word) {
        std::uint64_t zero_tops = 0;
        std::uint32_t zero_bits = 0;
        for (std::size_t k = 0; k < 4; ++k) {
            if (lane(word, k) == 0) {
                zero_tops |= std::uint64_t{0x8000} << (k * model::kLaneBits);
                zero_bits |= 1U << k;
            }
        }
        bool same = model::zero_lanes(word) == zero_tops;
        same = same && model::lane_bits(zero_tops) == zero_bits;
        if (zero_tops != 0) {
            const auto first = static_cast<std::size_t>(std::countr_zero(zero_bits));
            same = same && model::first_lane(zero_tops) == first;
        }
        return same;
    };

    constexpr std::array<std::uint64_t, 7> kEdges{0, 1, 0x7FFE, 0x7FFF, 0x8000, 0x8001, 0xFFFF};
    bool same = true;
    for (const std::uint64_t a : kEdges) {
        for (const std::uint64_t b : kEdges) {
            for (const std::uint64_t c : kEdges) {
                for (const std::uint64_t d : kEdges) {
                    same = same && check_word(a | (b << 16) | (c << 32) | (d << 48));
                }
            }
        }
    }
    // NOLINTNEXTLINE(bugprone-random-generator-seed): a fixed seed keeps the test reproducible.
    std::mt19937_64 rng(11);
    for (int i = 0; i < 100'000; ++i) {
        // A random word, and the same with random lanes cleared, so that
        // zero lanes are common.
        const std::uint64_t word = rng();
        const std::uint64_t cleared_lanes = rng();
        std::uint64_t cleared = word;
        for (std::size_t k = 0; k < 4; ++k) {
            if (((cleared_lanes >> k) & 1) != 0) cleared &= ~(std::uint64_t{0xFFFF} << (16 * k));
        }
        same = same && check_word(word) && check_word(cleared);
    }
    CHECK(same);
}

}  // namespace

void run_run_table_tests() {
    test_lane_helpers_match_plain_loops();
    test_runs_predict_what_slots_would();
    test_random_contexts_predict_what_slots_would();
    test_a_run_is_known();
    test_a_trained_slot_outlives_new_runs();
    test_a_lookup_reads_its_line();
}

}  // namespace cpress::test
