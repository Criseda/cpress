// TwoWayCoder: an arithmetic coder behind one call that runs either way,
// so a structured model, which decides what to code next, is written once.
//
//   code(bit, p12)   encoding: codes `bit`, unchanged
//                    decoding: sets `bit` to the decoded bit
//
// So a function above it takes a value, codes it and returns it: the value
// itself when encoding, the decoded one when decoding, and the caller goes
// on the same way in both directions. kDecoding is for the few places that
// must differ: reading or writing a field, and searching for a place versus
// walking to a known one.
#pragma once

#include "coder/arithmetic_coder.hpp"
#include "cpress/cpress.hpp"

#include <concepts>
#include <cstddef>
#include <cstdint>

namespace cpress::codec {

// A coder that codes one bit in either direction. p12 is P(bit = 1), in
// [kProbMin, kProbMax], as everywhere.
template <typename C>
concept TwoWayCoder = requires(C& coder, int& bit, std::uint32_t p12) {
    { coder.code(bit, p12) } noexcept -> std::same_as<void>;
    { C::kDecoding } -> std::convertible_to<bool>;
};

class EncodingCoder {
public:
    static constexpr bool kDecoding = false;

    // Appends to `output`; bytes already in it are left alone.
    explicit EncodingCoder(Bytes& output) noexcept : encoder_(output) {}

    void code(int& bit, std::uint32_t p12) noexcept {
        encoder_.encode(bit, p12);
    }

    // Writes the coder's flush bytes. Call exactly once, after the last bit.
    void finish() noexcept {
        encoder_.finish();
    }

private:
    coder::Encoder encoder_;
};

class DecodingCoder {
public:
    static constexpr bool kDecoding = true;

    // The payload must outlive the coder, or until read_on() hands it
    // another span.
    explicit DecodingCoder(ByteView payload) noexcept : decoder_(payload) {}

    void code(int& bit, std::uint32_t p12) noexcept {
        bit = decoder_.decode(p12);
    }

    // As coder::Decoder's.
    [[nodiscard]] bool overrun() const noexcept {
        return decoder_.overrun();
    }
    [[nodiscard]] std::uint64_t consumed() const noexcept {
        return decoder_.consumed();
    }
    [[nodiscard]] std::size_t unread() const noexcept {
        return decoder_.unread();
    }
    void read_on(ByteView window) noexcept {
        decoder_.read_on(window);
    }

private:
    coder::Decoder decoder_;
};

static_assert(TwoWayCoder<EncodingCoder>);
static_assert(TwoWayCoder<DecodingCoder>);

}  // namespace cpress::codec
