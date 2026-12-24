// Followers: the context is what followed the last bytes before, and asking
// for it ahead of add() gives what add() leaves.
#include "check.hpp"

#include "model/followers.hpp"

#include <cstdint>
#include <random>
#include <string_view>

namespace cpress::test {
namespace {

using model::Followers;

// Feeds `text` and returns the context after it.
std::uint64_t context_of(std::string_view text) {
    Followers followers;
    std::uint64_t history = 0;
    std::uint64_t context = 0;
    for (const char c : text) {
        const auto byte = static_cast<std::uint8_t>(c);
        context = followers.context_after(history, byte);
        followers.add(history, byte);
        history = (history << 8) | byte;
    }
    return context;
}

// Two texts that share nothing but what followed their last bytes: 'x' by
// 1, 2 and 3, and "yx" by 2 and 3.
void test_context_is_what_followed() {
    const std::uint64_t context = context_of("x1 yx2 yx3 yx");
    CHECK(context ==
          (std::uint64_t{'x'} << 40 | std::uint64_t{'2'} << 32 | std::uint64_t{'3'} << 24 |
           std::uint64_t{'1'} << 16 | std::uint64_t{'2'} << 8 | std::uint64_t{'3'}));
    CHECK(context == context_of("other: x1, yx2, yx3, yx"));
    CHECK(context != context_of("x1 yx2 yx4 yx"));
}

// Three bytes in random order often follow themselves, which is when add()
// changes the entries context_after() reads.
void test_context_ahead_is_context_after_adding() {
    // NOLINTNEXTLINE(bugprone-random-generator-seed): a fixed seed keeps the test reproducible.
    std::mt19937_64 rng(0xF0110);
    Followers followers;
    std::uint64_t history = 0;
    bool same = true;
    for (int i = 0; i < 2'000; ++i) {
        const auto byte = static_cast<std::uint32_t>(rng() % 3);
        const std::uint64_t ahead = followers.context_after(history, byte);
        followers.add(history, byte);
        // Asked again once `byte` is in, after a byte that shares the entry
        // looked at but not the one add() is still to change.
        const std::uint64_t after_one = followers.context_after(0xFFFF, byte) & 0xFFFFFF;
        const std::uint64_t after_two =
            followers.context_after(0xFF00 | (history & 0xFF), byte) >> 24;
        same = same && (ahead & 0xFFFFFF) == after_one && (ahead >> 24) == after_two;
        history = (history << 8) | byte;
    }
    CHECK(same);
}

}  // namespace

void run_followers_tests() {
    test_context_is_what_followed();
    test_context_ahead_is_context_after_adding();
}

}  // namespace cpress::test
