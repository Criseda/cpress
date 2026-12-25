// Followers: an indirect context. Not the last bytes themselves, but what
// followed them before: the three bytes that last came after the last byte,
// and the two that last came after the last two. Places whose recent past
// agrees share a context, whatever longer history they have.
//
// Memory: 129 KiB.
//
// Technique: indirectModel in Matt Mahoney's paq8l (2007).
#pragma once

#include "model/table_allocator.hpp"

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>

namespace cpress::model {

class Followers {
public:
    // Throws std::bad_alloc if there is no memory.
    Followers() : after_two_(kPairs) {}

    [[nodiscard]] static constexpr std::uint64_t memory_bytes() noexcept {
        return (kBytes * sizeof(std::uint32_t)) + (kPairs * sizeof(std::uint16_t));
    }

    // Learns that `byte` followed `history`, whose newest byte is lowest.
    void add(std::uint64_t history, std::uint32_t byte) noexcept {
        assert(byte <= 0xFF);
        after_one_[last(history)] = appended(after_one_[last(history)], byte);
        after_two_[last_two(history)] = appended(after_two_[last_two(history)], byte);
    }

    // The context for the byte after `byte`, if `byte` follows `history` and
    // add() has not been told yet: 48 bits. What add() is about to change is
    // counted in, so this is what add() leaves.
    [[nodiscard]] std::uint64_t context_after(std::uint64_t history,
                                              std::uint32_t byte) const noexcept {
        assert(byte <= 0xFF);
        const std::uint64_t next = (history << 8) | byte;
        std::uint32_t after_one = after_one_[last(next)];
        if (last(next) == last(history)) after_one = appended(after_one, byte);
        std::uint16_t after_two = after_two_[last_two(next)];
        if (last_two(next) == last_two(history)) after_two = appended(after_two, byte);
        return after_one | (std::uint64_t{after_two} << 24) | (std::uint64_t{byte} << 40);
    }

private:
    static constexpr std::size_t kBytes = 256;
    static constexpr std::size_t kPairs = kBytes * kBytes;

    [[nodiscard]] static constexpr std::size_t last(std::uint64_t history) noexcept {
        return history & 0xFF;
    }
    [[nodiscard]] static constexpr std::size_t last_two(std::uint64_t history) noexcept {
        return history & 0xFFFF;
    }

    // The last three followers and `byte`, without the oldest; or the last
    // two.
    [[nodiscard]] static constexpr std::uint32_t appended(std::uint32_t three,
                                                          std::uint32_t byte) noexcept {
        return ((three << 8) | byte) & 0xFFFFFF;
    }
    [[nodiscard]] static constexpr std::uint16_t appended(std::uint16_t two,
                                                          std::uint32_t byte) noexcept {
        return static_cast<std::uint16_t>((std::uint32_t{two} << 8) | byte);
    }

    std::array<std::uint32_t, kBytes> after_one_{};  // the last three after each byte
    TableArray<std::uint16_t> after_two_;            // the last two after each pair
};

}  // namespace cpress::model
