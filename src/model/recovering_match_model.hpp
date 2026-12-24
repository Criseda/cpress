// RecoveringMatchModel: MatchModel (match_model.hpp) for data that repeats
// with differences: tables, code, records. It bets that the byte that
// followed the same bytes last time follows them now, and:
//
//   - looks for the last 16 bytes first, then for the last few, so that it
//     finds the longer of two repeats;
//   - after a wrong bet goes on from the next byte, since a repeat with one
//     byte changed usually goes on, until 16 bets in a row are wrong;
//   - gives a second prediction, learned per byte it expects: some bytes
//     are more often right than others.
//
// State: a ring of the last 2^buffer_bits bytes, two hash tables of
// positions, and the current match. The caller passes in the partial byte
// (predict()) and the history (push_byte()).
//
// Stale or aliased positions cost compression, never safety: every read is
// masked into the ring and every candidate verified.
//
// Memory: 2^buffer_bits + 2 * 4 * 2^hash_bits bytes, on large pages where
// granted, and two small maps.
//
// Technique: lpaq1's match model (Matt Mahoney, 2007).
#pragma once

#include "model/context_table.hpp"
#include "model/logistic.hpp"
#include "model/match_model.hpp"
#include "model/prefetch.hpp"
#include "model/probability_map.hpp"
#include "model/table_allocator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace cpress::model {

class RecoveringMatchModel {
public:
    // The longest a match counts. A lookup compares at most this many bytes.
    static constexpr std::uint32_t kMaxLength = MatchModel::kMaxLength;

    // The bytes hashed to look for a long match. One is looked for only
    // while the match running is shorter than this.
    static constexpr std::uint32_t kLongLength = 16;

    // The bytes hashed otherwise, and the least that must agree. Set for the
    // data by set_min_length().
    static constexpr std::uint32_t kLeastMinLength = 1;
    static constexpr std::uint32_t kGreatestMinLength = 7;

    // Classes of match length, for the mixer: none, under 16, under 32, and
    // 32 or more.
    static constexpr std::uint32_t kMixerContexts = 4;

    [[nodiscard]] static constexpr std::uint64_t memory_bytes(int buffer_bits,
                                                              int hash_bits) noexcept {
        return (std::uint64_t{1} << buffer_bits) +
               (2 * (std::uint64_t{1} << hash_bits) * sizeof(std::uint32_t)) +
               ProbabilityMap::memory_bytes(kLengthContexts) +
               ProbabilityMap::memory_bytes(kExpectedContexts);
    }

    // Allocates a 2^buffer_bits buffer and two 2^hash_bits hash tables,
    // zeroed. Throws std::bad_alloc if there is no memory.
    RecoveringMatchModel(int buffer_bits, int hash_bits, std::uint32_t min_length)
        : buffer_(std::size_t{1} << buffer_bits),
          positions_(std::size_t{1} << hash_bits),
          long_positions_(std::size_t{1} << hash_bits),
          by_length_(std::vector<std::uint32_t>(kLengthContexts, kP22One / 2)),
          by_expected_(std::vector<std::uint32_t>(kExpectedContexts, kP22One / 2)),
          hash_shift_(64 - hash_bits) {
        assert(buffer_bits >= 1 && buffer_bits <= 31);  // a distance within it fits 32 bits
        assert(hash_bits >= 1 && hash_bits <= 32);
        set_min_length(min_length);
    }

    // Changes how many bytes have to agree, from the next byte on.
    void set_min_length(std::uint32_t min_length) noexcept {
        assert(min_length >= kLeastMinLength && min_length <= kGreatestMinLength);
        min_length_ = min_length;
        context_mask_ = (std::uint64_t{1} << (8 * min_length)) - 1;
    }

    // The match's two predictions of the next bit, stretched; both 0, which
    // a mixer ignores, if there is no match.
    struct Prediction {
        std::int32_t by_length = 0;    // from its length and its recent misses
        std::int32_t by_expected = 0;  // from the byte it expects
    };

    // `partial` is the byte's bits so far after a leading 1, 1 to 255.
    // Remembers the expected bit and the contexts for update().
    [[nodiscard]] Prediction predict(std::uint32_t partial) noexcept {
        assert(partial >= 1 && partial <= 0xFF);
        if (length_ == 0) return {};
        const std::uint32_t expected = byte_at(pointer_);
        const auto bits_known = static_cast<std::uint32_t>(std::bit_width(partial)) - 1;
        expected_bit_ = (expected >> (7 - bits_known)) & 1;
        return {.by_length = stretch(by_length_.p12(length_context())),
                .by_expected = stretch(by_expected_.p12(expected_context(expected, bits_known)))};
    }

    // Learns `bit`, if a match predicted it. A bit that disagrees ends the
    // match for the rest of the byte.
    void update(int bit) noexcept {
        assert(bit == 0 || bit == 1);
        if (length_ == 0) return;
        by_length_.update(bit);
        by_expected_.update(bit);
        if (std::cmp_not_equal(bit, expected_bit_)) {
            length_ = 0;
            missed_ = true;
        }
    }

    // A whole byte is known: the newest byte of `history`. It joins the
    // buffer, and the match goes on, starts, recovers or ends.
    void push_byte(std::uint64_t history) noexcept {
        older_ = older_before(history);
        recent_ = history;
        buffer_[static_cast<std::size_t>(position_ & (buffer_.size() - 1))] =
            static_cast<std::uint8_t>(history & 0xFF);
        ++position_;

        if (length_ > 0 || missed_) {
            misses_ = (misses_ << 1) | static_cast<std::uint32_t>(missed_);
            ++pointer_;
        }
        if (length_ > 0) length_ = std::min(length_ + 1, kMaxLength);

        std::uint32_t& position = positions_[hash_slot(history)];
        std::uint32_t& long_position = long_positions_[long_hash_slot(recent_, older_)];
        if (length_ == 0) look_at(position);
        if (length_ < kLongLength) look_at(long_position);
        position = static_cast<std::uint32_t>(position_);
        long_position = static_cast<std::uint32_t>(position_);

        if (length_ == 0 && missed_ && (misses_ & kGiveUpMask) != kGiveUpMask) length_ = 1;
        missed_ = false;
    }

    // The match length class, 0 to kMixerContexts - 1: none (or ended this
    // byte), under 16, under 32, 32 or more.
    [[nodiscard]] std::uint32_t mixer_context() const noexcept {
        if (length_ == 0) return 0;
        if (length_ < kShortMatch) return 1;
        return length_ < kLongMatch ? 2 : 3;
    }

    // Starts loading the hash table entries that push_byte(history) will
    // read and write. A hint: it changes nothing in the model.
    void prefetch_after(std::uint64_t history) const noexcept {
        model::prefetch(&positions_[hash_slot(history)]);
        model::prefetch(&long_positions_[long_hash_slot(history, older_before(history))]);
    }

    // How many bytes the running match has agreed since it was found or
    // last missed, or 0 if none is running.
    [[nodiscard]] std::uint32_t length() const noexcept {
        return length_;
    }

    // While a match runs, its guess at the byte `ahead` bytes on: 0 is the
    // byte about to be coded. Meaningless, but harmless, when length() is 0.
    [[nodiscard]] std::uint32_t predicted_byte(std::uint32_t ahead) const noexcept {
        return byte_at(pointer_ + ahead);
    }

    // The byte `distance` bytes before the one about to be coded: 1 is the
    // last. Some other byte, or 0, if the buffer does not reach back so far.
    [[nodiscard]] std::uint32_t byte_back(std::uint64_t distance) const noexcept {
        return byte_at(position_ - distance);
    }

    // Copies the last bytes.size() bytes, the newest last.
    void copy_last(std::span<std::uint8_t> bytes) const noexcept {
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            bytes[i] = static_cast<std::uint8_t>(byte_back(bytes.size() - i));
        }
    }

private:
    static constexpr std::uint32_t kShortMatch = 16;
    static constexpr std::uint32_t kLongMatch = 32;

    // The last 16 bets, all wrong: the match ends.
    static constexpr std::uint32_t kGiveUpMask = 0xFFFF;

    // The first map's contexts: the length class, how many of the last 8
    // bets were wrong, 7 counting as 8, and the bit expected.
    static constexpr std::uint32_t kLengthClasses = MatchModel::kLengthClasses;
    static constexpr std::uint32_t kMissCounts = 8;
    static constexpr std::size_t kLengthContexts = std::size_t{2} * kLengthClasses * kMissCounts;

    // The second map's: the length in four classes, the byte expected, the
    // bits of it known, and whether the last bet was wrong.
    static constexpr std::uint32_t kExpectedLengths = 4;
    static constexpr std::size_t kExpectedContexts = std::size_t{kExpectedLengths} * 256 * 8 * 2;

    // An arbitrary odd constant, to tell the older 8 bytes from the newer.
    static constexpr std::uint64_t kOlderKey = 0x9FB21C651E98DF25;

    [[nodiscard]] std::size_t length_context() const noexcept {
        const auto misses = static_cast<std::uint32_t>(std::popcount(misses_ & 0xFF));
        const std::uint32_t miss_count = std::min(misses, kMissCounts - 1);
        return (2 * ((std::size_t{miss_count} * kLengthClasses) + detail::length_class(length_))) +
               expected_bit_;
    }

    [[nodiscard]] std::size_t expected_context(std::uint32_t expected,
                                               std::uint32_t bits_known) const noexcept {
        const std::uint32_t length = length_ < kShortMatch / 2 ? 0 : mixer_context();
        return (((((std::size_t{length} * 256) + expected) * 8) + bits_known) * 2) + (misses_ & 1);
    }

    // Each entry is a hash of the bytes before a position; the 64-bit
    // products wrap.
    [[nodiscard]] std::size_t hash_slot(std::uint64_t history) const noexcept {
        return static_cast<std::size_t>(((history & context_mask_) * kHashMultiplier) >>
                                        hash_shift_);
    }
    [[nodiscard]] std::size_t long_hash_slot(std::uint64_t recent,
                                             std::uint64_t older) const noexcept {
        static_assert(kLongLength == 2 * sizeof(std::uint64_t));
        const std::uint64_t hash = recent + (older * kOlderKey);
        return static_cast<std::size_t>(((hash ^ (hash >> 29)) * kHashMultiplier) >> hash_shift_);
    }

    // The 8 bytes before those of `history`, one byte on from recent_.
    [[nodiscard]] std::uint64_t older_before(std::uint64_t history) const noexcept {
        assert((history >> 8) == (recent_ & (~std::uint64_t{0} >> 8)));
        static_cast<void>(history);
        return (older_ << 8) | (recent_ >> 56);
    }

    [[nodiscard]] std::uint32_t byte_at(std::uint64_t position) const noexcept {
        return buffer_[static_cast<std::size_t>(position & (buffer_.size() - 1))];
    }

    // Moves the match to `candidate`, a position, if more bytes before it
    // agree with the bytes before here than the match has, and at least
    // min_length_. At most kMaxLength comparisons.
    void look_at(std::uint32_t candidate) noexcept {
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
        if (agreed < min_length_ || agreed <= length_) return;
        length_ = agreed;
        pointer_ = earlier;
        misses_ = 0;
    }

    TableArray<std::uint8_t> buffer_;           // byte at position p is at p mod its size
    TableArray<std::uint32_t> positions_;       // hash of min_length_ bytes -> position after them
    TableArray<std::uint32_t> long_positions_;  // the same for kLongLength bytes; 0 if none
    ProbabilityMap by_length_;                  // length_context() -> P(1)
    ProbabilityMap by_expected_;                // expected_context() -> P(1)
    int hash_shift_;                            // 64 - hash_bits
    std::uint32_t min_length_ = 0;
    std::uint64_t context_mask_ = 0;  // the last min_length_ bytes of a history
    std::uint64_t recent_ = 0;        // the last 8 bytes, newest lowest
    std::uint64_t older_ = 0;         // the 8 before them
    std::uint64_t position_ = 0;      // bytes seen
    std::uint64_t pointer_ = 0;       // the position of the byte the match predicts
    std::uint32_t length_ = 0;        // bytes the match has agreed, or 0 for none
    std::uint32_t misses_ = 0;        // the match's bets, newest lowest: 1 for a wrong one
    bool missed_ = false;             // the byte being coded is not the one expected
    std::uint32_t expected_bit_ = 0;  // the bit the last predict() expected
};

}  // namespace cpress::model
