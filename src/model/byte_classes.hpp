// Byte classes: a coarse name for each byte value, and codec 7's keys from
// the classes of the last few bytes. Exact bytes see "the " and "and " as
// strangers; their classes see a short word just ending. Twelve classes
// reach back further than any byte order, in far fewer contexts.
//
// Sixteen classes, this project's own, for the word stream (control bytes
// are its flags; 128 and up its codes and UTF-8):
//
//   0   control bytes, but line feed        8   , ; :
//   1   line feed                           9   ' "
//   2   space                               10  ( )
//   3   digits                              11  [ ]
//   4   lower case                          12  { } |
//   5   upper case                          13  < > \ /
//   6   128 and up                          14  = & # *
//   7   . ! ?                               15  the rest
//
// The history is a 64-bit word of 4-bit classes, newest lowest, starting
// at 0.
//
// Technique: class contexts and class-chosen weights are mcm's (Mathieu
// Chartier, 2015), read and not copied.
#pragma once

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace cpress::model::classes {

inline constexpr int kClassBits = 4;
inline constexpr std::uint32_t kClassCount = 1U << kClassBits;

namespace detail {

// The punctuation classes, 7 to 14, by their members.
inline constexpr std::uint8_t kFirstPunctuation = 7;
inline constexpr std::array<std::string_view, 8> kPunctuation{".!?", ",;:", "'\"",   "()",
                                                              "[]",  "{}|", "<>\\/", "=&#*"};

// Every byte value's class, as the table at the top of this file lists.
[[nodiscard]] constexpr std::array<std::uint8_t, 256> make_classes() noexcept {
    std::array<std::uint8_t, 256> table{};
    for (std::uint32_t byte = 0; byte < table.size(); ++byte) {
        std::uint8_t value = 15;
        if (byte < 0x20) value = 0;
        if (byte >= '0' && byte <= '9') value = 3;
        if (byte >= 'a' && byte <= 'z') value = 4;
        if (byte >= 'A' && byte <= 'Z') value = 5;
        if (byte >= 0x80) value = 6;
        table[byte] = value;
    }
    table['\n'] = 1;
    table[' '] = 2;
    for (std::size_t i = 0; i < kPunctuation.size(); ++i) {
        for (const char member : kPunctuation[i]) {
            table[static_cast<std::uint8_t>(member)] =
                static_cast<std::uint8_t>(kFirstPunctuation + i);
        }
    }
    return table;
}

inline constexpr std::array<std::uint8_t, 256> kClassOf = make_classes();

// The last `count` classes of `history`, the rest cleared.
[[nodiscard]] constexpr std::uint64_t last(std::uint64_t history, int count) noexcept {
    assert(count > 0 && count * kClassBits < 64);
    return history & ((std::uint64_t{1} << (count * kClassBits)) - 1);
}

// Folds a product's high bits into its low bits, as words::mix() does, so
// the bits the marker shift drops still count.
[[nodiscard]] constexpr std::uint64_t fold(std::uint64_t hash) noexcept {
    return hash ^ (hash >> 29);
}

}  // namespace detail

// The class of `byte`, 0 to kClassCount - 1.
[[nodiscard]] constexpr std::uint32_t class_of(std::uint32_t byte) noexcept {
    assert(byte <= 0xFF);
    return detail::kClassOf[byte];
}

// The class history after `byte`, if `history` is the one before it.
[[nodiscard]] constexpr std::uint64_t next_history(std::uint64_t history,
                                                   std::uint32_t byte) noexcept {
    return (history << kClassBits) | class_of(byte);
}

// The classes the two class tables are keyed by: twelve and six.
inline constexpr int kLongClasses = 12;
inline constexpr int kShortClasses = 6;

// Each key multiplies the classes by an arbitrary odd constant, adds a
// small one of its own, and folds; the short key adds kShortOffset first.
inline constexpr std::uint64_t kLongKey = 0x9FB21C651E98DF25;
inline constexpr std::uint64_t kShortKey = 0xD6E8FEB86659FD93;
inline constexpr std::uint64_t kShortOffset = 0x100000;

// The long class table's key, before the marker.
[[nodiscard]] constexpr std::uint64_t long_key(std::uint64_t history) noexcept {
    return detail::fold((detail::last(history, kLongClasses) * kLongKey) + 3);
}

// The short class table's key, before the marker.
[[nodiscard]] constexpr std::uint64_t short_key(std::uint64_t history) noexcept {
    return detail::fold(((detail::last(history, kShortClasses) + kShortOffset) * kShortKey) + 5);
}

// The classes of the last two bytes, 0 to kClassCount^2 - 1: what codec 7's
// mixer weights and its first APM are chosen by.
[[nodiscard]] constexpr std::uint32_t last_two(std::uint64_t history) noexcept {
    return static_cast<std::uint32_t>(detail::last(history, 2));
}

}  // namespace cpress::model::classes
