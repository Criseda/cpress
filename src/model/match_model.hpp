// MatchModel: predicts that the data repeats. It finds the last place the
// last kMinLength bytes occurred and bets the byte that followed then
// follows now. Context tables stop at a few bytes; a match can run for
// thousands, and the longer it runs the more it is believed.
//
// State: a ring of the last 2^buffer_bits bytes, a hash table of positions
// keyed by the last kMinLength bytes, and the current match. The caller
// passes in the partial byte (predict()) and the history (push_byte()).
//
// At a byte boundary a running match that was right grows by one; with none
// running, the hash table proposes a position, verified backwards against
// the buffer. Per bit, a running match predicts its byte's next bit, through
// a map learned per length class; a wrong bit ends it. With no match the
// input is 0, which the mixer ignores.
//
// Stale or aliased positions cost compression, never safety: every read is
// masked into the ring and every candidate verified.
//
// Memory: 2^buffer_bits + 4 * 2^hash_bits bytes, on large pages where
// granted, and a small map.
//
// Technique: lpaq1's match model (Matt Mahoney, 2007); the single length of
// 7, the length cap and the length classes are this project's own.
#pragma once

#include "model/context_table.hpp"
#include "model/logistic.hpp"
#include "model/prefetch.hpp"
#include "model/probability_map.hpp"
#include "model/table_allocator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace cpress::model {

namespace detail {

// Matches shorter than this get a class each; longer ones one class per
// power of two.
inline constexpr std::uint32_t kExactMatchLengths = 16;

// The class of a match `length` long: the length itself below
// kExactMatchLengths, then one class per power of two.
[[nodiscard]] constexpr std::uint32_t length_class(std::uint32_t length) noexcept {
    if (length < kExactMatchLengths) return length;
    return kExactMatchLengths + static_cast<std::uint32_t>(std::bit_width(length)) -
           static_cast<std::uint32_t>(std::bit_width(kExactMatchLengths));
}

}  // namespace detail

class MatchModel {
public:
    // How many bytes must agree before a match is used: the length of the
    // context hashed to find one.
    static constexpr std::uint32_t kMinLength = 7;

    // The longest a match counts. A lookup compares at most this many bytes.
    static constexpr std::uint32_t kMaxLength = 65535;

    // Classes of match length, for the mixer: none, under 16, under 32, and
    // 32 or more.
    static constexpr std::uint32_t kMixerContexts = 4;

    // The map's contexts: an expected bit for each length class.
    static constexpr std::uint32_t kLengthClasses = detail::length_class(kMaxLength) + 1;
    static constexpr std::size_t kMapContexts = 2 * std::size_t{kLengthClasses};
    static_assert(kLengthClasses == 28);

    [[nodiscard]] static constexpr std::uint64_t memory_bytes(int buffer_bits,
                                                              int hash_bits) noexcept {
        return (std::uint64_t{1} << buffer_bits) +
               ((std::uint64_t{1} << hash_bits) * sizeof(std::uint32_t)) +
               ProbabilityMap::memory_bytes(kMapContexts);
    }

    // Allocates a 2^buffer_bits buffer and a 2^hash_bits hash table, zeroed.
    // Throws std::bad_alloc if there is no memory.
    MatchModel(int buffer_bits, int hash_bits)
        : buffer_(std::size_t{1} << buffer_bits),
          positions_(std::size_t{1} << hash_bits),
          map_(kHalfMap),
          hash_shift_(64 - hash_bits) {
        assert(buffer_bits >= 1 && buffer_bits <= 31);  // a distance within it fits 32 bits
        assert(hash_bits >= 1 && hash_bits <= 32);
    }

    // The match's prediction of the next bit, stretched, or 0 if there is no
    // match. `partial` is the byte's bits so far after a leading 1, 1 to 255.
    // Remembers the expected bit and the map's context for update().
    [[nodiscard]] std::int32_t predict(std::uint32_t partial) noexcept {
        assert(partial >= 1 && partial <= 0xFF);
        if (length_ == 0) return 0;
        // bit_width(partial) - 1 bits of the byte are known, so the next is
        // bit 8 - bit_width(partial) of the predicted byte.
        expected_bit_ = (byte_at(pointer_) >> (8 - std::bit_width(partial))) & 1;
        return stretch(map_.p12((2 * std::size_t{detail::length_class(length_)}) + expected_bit_));
    }

    // Learns `bit`, if a match predicted it; a bit that disagrees ends the
    // match until the next lookup.
    void update(int bit) noexcept {
        assert(bit == 0 || bit == 1);
        if (length_ == 0) return;
        map_.update(bit);
        if (std::cmp_not_equal(bit, expected_bit_)) length_ = 0;
    }

    // A whole byte is known: the newest byte of `history`. It joins the
    // buffer; a running match grows (every bit agreed, or it would have
    // ended); with none running, one is looked for.
    void push_byte(std::uint64_t history) noexcept {
        buffer_[static_cast<std::size_t>(position_ & (buffer_.size() - 1))] =
            static_cast<std::uint8_t>(history & 0xFF);
        ++position_;
        if (length_ > 0) {
            length_ = std::min(length_ + 1, kMaxLength);
            ++pointer_;
        }
        if (position_ < kMinLength) return;

        const std::size_t slot = hash_slot(history);
        if (length_ == 0) find_match(positions_[slot]);
        positions_[slot] = static_cast<std::uint32_t>(position_);
    }

    // The match length class, 0 to kMixerContexts - 1: none (or ended this
    // byte), under 16, under 32, 32 or more.
    [[nodiscard]] std::uint32_t mixer_context() const noexcept {
        if (length_ == 0) return 0;
        if (length_ < kShortMatch) return 1;
        if (length_ < kLongMatch) return 2;
        return 3;
    }

    // Starts loading the hash table entry that push_byte(history) will read
    // and write into the cache. A hint: it changes nothing in the model.
    void prefetch_after(std::uint64_t history) const noexcept {
        model::prefetch(&positions_[hash_slot(history)]);
    }

    // How many bytes the running match has agreed, or 0 if none is running.
    [[nodiscard]] std::uint32_t length() const noexcept {
        return length_;
    }

    // While a match runs, its guess at the byte `ahead` bytes on: 0 is the
    // byte about to be coded. Meaningless, but harmless, when length() is 0.
    [[nodiscard]] std::uint32_t predicted_byte(std::uint32_t ahead) const noexcept {
        return byte_at(pointer_ + ahead);
    }

    // For tests.
    // The bit the last predict() expected. Only meaningful if length() was
    // more than 0 then.
    [[nodiscard]] std::uint32_t expected_bit() const noexcept {
        return expected_bit_;
    }

private:
    static constexpr std::uint32_t kShortMatch = 16;
    static constexpr std::uint32_t kLongMatch = 32;
    static_assert(kMinLength < kShortMatch && kLongMatch <= kMaxLength);

    // The last kMinLength bytes of a history.
    static constexpr std::uint64_t kContextMask = (std::uint64_t{1} << (8 * kMinLength)) - 1;
    static_assert(kMinLength < 8, "the context fits in a 64-bit history");

    // Every map entry starts at one half, which stretches to 0.
    static constexpr std::array<std::uint32_t, kMapContexts> kHalfMap = [] {
        std::array<std::uint32_t, kMapContexts> p22{};
        p22.fill(kP22One / 2);
        return p22;
    }();

    // The hash table entry for the last kMinLength bytes of `history`. The
    // 64-bit product wraps; that is the hash, as in context_table.hpp.
    [[nodiscard]] std::size_t hash_slot(std::uint64_t history) const noexcept {
        return static_cast<std::size_t>(((history & kContextMask) * kHashMultiplier) >>
                                        hash_shift_);
    }

    [[nodiscard]] std::uint32_t byte_at(std::uint64_t position) const noexcept {
        return buffer_[static_cast<std::size_t>(position & (buffer_.size() - 1))];
    }

    // Starts a match at `candidate` if at least kMinLength bytes before it
    // agree with the bytes before here. At most kMaxLength comparisons, and
    // only on bytes where no match runs.
    void find_match(std::uint32_t candidate) noexcept {
        // The bytes the buffer holds, all of them before position_.
        const std::uint64_t held = std::min<std::uint64_t>(position_, buffer_.size());
        const std::uint32_t distance = static_cast<std::uint32_t>(position_) - candidate;
        if (candidate == 0 || distance >= held) return;  // empty, or older than the buffer

        // Never read a byte older than the buffer holds: the earlier side
        // has held - distance bytes before it.
        const std::uint64_t earlier = position_ - distance;
        const auto limit =
            static_cast<std::uint32_t>(std::min<std::uint64_t>(held - distance, kMaxLength));
        std::uint32_t agreed = 0;
        while (agreed < limit && byte_at(earlier - 1 - agreed) == byte_at(position_ - 1 - agreed)) {
            ++agreed;
        }
        if (agreed < kMinLength) return;
        length_ = agreed;
        pointer_ = earlier;
    }

    TableArray<std::uint8_t> buffer_;      // byte at position p is at p mod its size
    TableArray<std::uint32_t> positions_;  // context hash -> position after it, or 0
    ProbabilityMap map_;                   // length class and expected bit -> P(1)
    int hash_shift_;                       // 64 - hash_bits
    std::uint64_t position_ = 0;           // bytes seen
    std::uint64_t pointer_ = 0;            // the position of the byte the match predicts
    std::uint32_t length_ = 0;             // bytes the match has agreed, or 0 for none
    std::uint32_t expected_bit_ = 0;       // the bit the last predict() expected
};

}  // namespace cpress::model
