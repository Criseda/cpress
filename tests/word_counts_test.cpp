// WordCounts: the counts are a std::map's, through growth of its table and
// more records than one chunk holds, and the words come in the order seen.
#include "check.hpp"

#include "text/word_counts.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cpress::test {
namespace {

using Counted = std::vector<std::pair<std::string, std::uint64_t>>;

Counted all_of(const text::WordCounts& counts) {
    Counted all;
    counts.for_each([&](std::string_view word, std::uint64_t count) {
        all.emplace_back(std::string(word), count);
    });
    return all;
}

void test_order_and_lengths() {
    const std::string longest(text::WordCounts::kMaxLetters, 'z');
    text::WordCounts counts;
    CHECK(all_of(counts).empty());
    for (const std::string_view word : {"the", "cat", "the", "a", "the", "ca", "cat"}) {
        counts.add(word);
    }
    counts.add(longest);
    CHECK(all_of(counts) == (Counted{{"the", 3}, {"cat", 2}, {"a", 1}, {"ca", 1}, {longest, 1}}));
}

// Enough distinct words to double the table several times and to fill more
// than one chunk: 100,000 records of 9 bytes and 8 letters or more are over
// a megabyte. Each word is drawn about three times.
void test_counts_match_a_map() {
    constexpr std::size_t kDistinct = 100'000;
    std::mt19937_64 rng(0xC0C7);
    text::WordCounts counts;
    std::map<std::string, std::uint64_t> expected;
    for (std::size_t i = 0; i < 3 * kDistinct; ++i) {
        std::string word = "letters";
        for (std::uint64_t n = rng() % kDistinct; n != 0; n /= 26) {
            word.push_back(static_cast<char>('a' + (n % 26)));
        }
        counts.add(word);
        ++expected[word];
    }
    Counted found = all_of(counts);
    std::ranges::sort(found);
    CHECK(found == Counted(expected.begin(), expected.end()));
}

}  // namespace

void run_word_counts_tests() {
    test_order_and_lengths();
    test_counts_match_a_map();
}

}  // namespace cpress::test
