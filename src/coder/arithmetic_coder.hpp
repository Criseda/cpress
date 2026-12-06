// Binary arithmetic coder: turns (bit, probability) pairs into bytes and
// back. The carryless 32-bit coder of Matt Mahoney's lpaq and paq8: an
// interval [low, high] narrows with each bit, and a byte goes out once the
// top bytes of low and high agree.
//
// Probabilities are p12s in [1, 4095] (model/predictor.hpp). Any p12 codes
// any bit correctly; a poor one only costs bits.
#pragma once

#include "cpress/cpress.hpp"
#include "model/predictor.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>

namespace cpress::coder {

// The coder's state is 32 bits wide. finish() writes this many bytes, and the
// decoder always holds this many that it has read but not yet used up.
inline constexpr std::size_t kCodeBytes = 4;

// The most payload bytes one decision moves past: after four shifts low is
// all zeros and high all ones. Decoder::read_on() counts on it.
inline constexpr std::size_t kMostBytesPerDecision = kCodeBytes;

namespace detail {

inline constexpr std::uint32_t kTopByteMask = 0xFF000000u;

// The point dividing [low, high] in proportion p12 : (4096 - p12); bit 1
// takes [low, mid], bit 0 [mid + 1, high]. Requires low < high. Since
// p12 < 4096, low <= mid < high, so neither half is empty.
[[nodiscard]] constexpr std::uint32_t split(std::uint32_t low, std::uint32_t high,
                                            std::uint32_t p12) noexcept {
    assert(low < high);
    assert(p12 >= model::kProbMin && p12 <= model::kProbMax);
    const std::uint64_t range = high - low;
    return low + static_cast<std::uint32_t>((range * p12) >> model::kProbBits);
}

// True while a byte can be shifted out. Once drained, low and high differ
// in their top byte, which keeps low < high.
[[nodiscard]] constexpr bool top_byte_settled(std::uint32_t low, std::uint32_t high) noexcept {
    return ((low ^ high) & kTopByteMask) == 0;
}

// Bytes shifted in: low continues with zeros, high with ones.
inline constexpr std::uint32_t kLowShiftIn = 0x00u;
inline constexpr std::uint32_t kHighShiftIn = 0xFFu;

}  // namespace detail

class Encoder {
public:
    // Appends to `output`; bytes already in it are left alone.
    explicit Encoder(Bytes& output) noexcept : output_(&output) {}

    // Codes `bit` given p12 = P(bit = 1) in [1, 4095]. Appends to a vector,
    // so it can allocate (and terminate if memory runs out): the one
    // exception to a per-bit loop without allocation; the driver reserves
    // ahead so growth is rare.
    // NOLINTNEXTLINE(bugprone-exception-escape): allocation failure terminates, by design.
    void encode(int bit, std::uint32_t p12) noexcept {
        assert(bit == 0 || bit == 1);
        const std::uint32_t mid = detail::split(low_, high_, p12);
        if (bit != 0) {
            high_ = mid;
        } else {
            low_ = mid + 1;
        }
        while (detail::top_byte_settled(low_, high_)) {
            output_->push_back(static_cast<std::uint8_t>(high_ >> 24));
            low_ = (low_ << 8) | detail::kLowShiftIn;
            high_ = (high_ << 8) | detail::kHighShiftIn;
        }
        assert(low_ < high_);
    }

    // Writes the four bytes of `low`. Call once, after the last bit.
    // NOLINTNEXTLINE(bugprone-exception-escape): allocation failure terminates, by design.
    void finish() noexcept {
        for (int shift = 24; shift >= 0; shift -= 8) {
            output_->push_back(static_cast<std::uint8_t>(low_ >> shift));
        }
    }

private:
    Bytes* output_;  // not owned
    std::uint32_t low_ = 0;
    std::uint32_t high_ = 0xFFFFFFFFu;
};

// Reads the payload from a span, whole or a window the caller moves with
// read_on(); never past what it was given.
class Decoder {
public:
    // Reads the first kCodeBytes payload bytes. The payload must outlive the
    // decoder, or until read_on() hands it another span.
    explicit Decoder(ByteView payload) noexcept : payload_(payload) {
        for (std::size_t i = 0; i < kCodeBytes; ++i) {
            code_ = (code_ << 8) | next_byte();
        }
    }

    // Returns the next bit, given the encoder's p12. Invariant, for any
    // payload: low <= code <= high.
    [[nodiscard]] int decode(std::uint32_t p12) noexcept {
        const std::uint32_t mid = detail::split(low_, high_, p12);
        assert(low_ <= code_ && code_ <= high_);
        const int bit = code_ <= mid ? 1 : 0;
        if (bit != 0) {
            high_ = mid;
        } else {
            low_ = mid + 1;
        }
        while (detail::top_byte_settled(low_, high_)) {
            low_ = (low_ << 8) | detail::kLowShiftIn;
            high_ = (high_ << 8) | detail::kHighShiftIn;
            code_ = (code_ << 8) | next_byte();
        }
        assert(low_ < high_);
        return bit;
    }

    // True once a read went past the end of the payload. Sticky. The caller
    // checks it outside the bit loop: this class never throws.
    [[nodiscard]] bool overrun() const noexcept {
        return overrun_;
    }

    // Payload bytes read so far. A correct payload is consumed exactly once
    // the last bit is decoded, so truncation and extension show.
    [[nodiscard]] std::uint64_t consumed() const noexcept {
        return read_before_ + position_;
    }

    // Bytes of the span it was last given that it has not read.
    [[nodiscard]] std::size_t unread() const noexcept {
        return payload_.size() - position_;
    }

    // Reads on from `window`: the unread() bytes, then the payload's next
    // ones. It must outlive the decoder or the next read_on(). Decoding is
    // unchanged if each decision has kMostBytesPerDecision bytes unread, or
    // the rest of the payload.
    void read_on(ByteView window) noexcept {
        assert(window.size() >= unread());
        read_before_ += position_;
        payload_ = window;
        position_ = 0;
    }

private:
    // Past the end it returns 0 and sets the overrun flag; position_ then
    // stops counting, so consumed() never exceeds the payload size.
    [[nodiscard]] std::uint32_t next_byte() noexcept {
        if (position_ >= payload_.size()) {
            overrun_ = true;
            return 0;
        }
        return payload_[position_++];
    }

    ByteView payload_;
    std::size_t position_ = 0;
    std::uint64_t read_before_ = 0;  // bytes read from spans before payload_
    bool overrun_ = false;
    std::uint32_t low_ = 0;
    std::uint32_t high_ = 0xFFFFFFFFu;
    std::uint32_t code_ = 0;
};

}  // namespace cpress::coder
