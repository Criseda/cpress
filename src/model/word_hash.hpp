// Word hashing for the word and bigram contexts.
//
// A letter is A-Z, a-z or any byte of 128 or more, so UTF-8 counts. All
// arithmetic wraps.
//   letter     word = (word + lowercase(byte) + 1) * kWordMultiplier
//   otherwise  if word != 0: previous = word; word = 0
#pragma once

#include "model/context_table.hpp"

#include <cstdint>

namespace cpress::model {

namespace words {

inline constexpr std::uint64_t kWordMultiplier = 0x100000001B3;  // the 64-bit FNV prime
inline constexpr std::uint64_t kWordKey1 = 0x2545F4914F6CDD1D;   // the word table's key
inline constexpr std::uint64_t kWordKey2 = 0xD6E8FEB86659FD93;   // the bigram table's key

[[nodiscard]] constexpr bool is_letter(std::uint32_t byte) noexcept {
    return (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || byte >= 0x80;
}

[[nodiscard]] constexpr std::uint32_t lowercase(std::uint32_t byte) noexcept {
    return (byte >= 'A' && byte <= 'Z') ? byte + ('a' - 'A') : byte;
}

// Folds the high bits of a product into its low bits, so that the top
// kMarkerBits, which the marker shift drops, still count.
[[nodiscard]] constexpr std::uint64_t mix(std::uint64_t hash) noexcept {
    return hash ^ (hash >> 29);
}

// A word key, before the marker: the word so far (0 between words).
[[nodiscard]] constexpr std::uint64_t word_key(std::uint64_t word) noexcept {
    return mix((word * kWordKey1) + 1);
}

// A bigram key, before the marker: the word so far and the word before it.
[[nodiscard]] constexpr std::uint64_t bigram_key(std::uint64_t word,
                                                 std::uint64_t previous) noexcept {
    return mix(((word + (previous * kHashMultiplier)) * kWordKey2) + 2);
}

// The words so far, as hashes.
struct Words {
    std::uint64_t word = 0;      // the current word; 0 between words
    std::uint64_t previous = 0;  // the last complete word
};

// The words after `byte`, which extends the current word or ends it.
[[nodiscard]] constexpr Words next_words(Words words, std::uint32_t byte) noexcept {
    if (is_letter(byte)) {
        return {.word = (words.word + lowercase(byte) + 1) * kWordMultiplier,
                .previous = words.previous};
    }
    if (words.word != 0) return {.word = 0, .previous = words.word};
    return words;
}

}  // namespace words

}  // namespace cpress::model
