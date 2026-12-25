// The bitwise codec driver: runs any Predictor through the arithmetic coder,
// a bit at a time, most significant bit first.
//
// This is the only place the two directions meet: model code is written
// once, as a Predictor, and both directions call it identically.
//
// A Prefetching predictor gets a hint before each byte: the encoder gives
// it the true bytes, the decoder asks it to guess, and also says after each
// bit how much of the byte it knows.
//
// A Flagging predictor may code a byte as one decision, "the byte is my
// guess". If it misses, the bits follow, and a bit it already knows
// (forced_bit()) is learned but not coded. The encoder's loop and
// decode_byte() mirror each other line by line.
//
// Both sides work a block at a time, so codecs can stream.
//
// Payload: the coder's output, then its four flush bytes. The container
// header holds the byte count; the payload must be consumed exactly.
#pragma once

#include "codec/buffer_stream.hpp"
#include "codec/payload_window.hpp"
#include "coder/arithmetic_coder.hpp"
#include "cpress/cpress.hpp"
#include "cpress/stream.hpp"
#include "model/predictor.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

namespace cpress::codec {

// Each coded bit leaves at most 4095/4096 of the coder's interval, so a
// payload byte stands for at most about 2,840 output bytes; 4096 is a safe
// ceiling. It holds from any point in a stream, so checking it never
// rejects a valid archive.
inline constexpr std::uint64_t kMaxExpansion = 4096;

// A flag codes a byte as one decision, so a Flagging predictor's ceiling is
// eight times as high.
inline constexpr std::uint64_t kMaxFlaggedExpansion = 8 * kMaxExpansion;

// The ceiling for a payload coded with P.
template <model::Predictor P>
inline constexpr std::uint64_t kMaxExpansionFor =
    model::Flagging<P> ? kMaxFlaggedExpansion : kMaxExpansion;

// How much output decode_bitwise reserves ahead, per payload byte. An archive
// may claim up to kMaxExpansion; only this much is allocated on the claim
// alone, and the rest as it is decoded.
inline constexpr std::uint64_t kReserveExpansion = 8;

namespace detail {

// a * b, or the largest representable value if the product would overflow.
[[nodiscard]] constexpr std::uint64_t saturating_multiply(std::uint64_t a,
                                                          std::uint64_t b) noexcept {
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    return (b != 0 && a > kMax / b) ? kMax : a * b;
}

// Throws unless `output_bytes` could come from `payload_bytes`, at most
// `max_expansion` bytes for each.
inline void require_within_expansion(std::uint64_t output_bytes, std::uint64_t payload_bytes,
                                     std::uint64_t max_expansion) {
    if (output_bytes > saturating_multiply(payload_bytes, max_expansion)) {
        throw Error("corrupt archive: header claims more data than the payload can hold");
    }
}

// The bit about to be coded, if the predictor knows it already. Only a
// Flagging predictor can.
template <model::Predictor P>
[[nodiscard]] std::optional<int> forced_bit(const P& predictor) noexcept {
    if constexpr (model::Flagging<P>) {
        return predictor.forced_bit();
    } else {
        return std::nullopt;
    }
}

// The byte BitwiseEncoder coded, read back: its flag, if the predictor
// offers one, then its bits unless the flag hit.
template <model::Predictor P>
[[nodiscard]] std::uint8_t decode_byte(P& predictor, coder::Decoder& decoder) {
    if constexpr (model::Flagging<P>) {
        if (predictor.offer_flag()) {
            const std::uint32_t guess = predictor.guess();
            const int hit = decoder.decode(predictor.predict_flag());
            predictor.update_flag(hit);
            if (hit != 0) return static_cast<std::uint8_t>(guess);
        }
    }
    std::uint32_t byte = 0;
    for (int bits = 1; bits <= 8; ++bits) {
        const std::uint32_t p12 = predictor.predict();
        const std::optional<int> forced = forced_bit(predictor);
        const int bit = forced.has_value() ? *forced : decoder.decode(p12);
        predictor.update(bit);
        if constexpr (model::Prefetching<P>) predictor.prefetch_decoded(bits);
        byte = (byte * 2) + static_cast<std::uint32_t>(bit);
    }
    return static_cast<std::uint8_t>(byte);
}

}  // namespace detail

// Codes bytes with `predictor`, a block at a time, appending the payload to
// `output`. The predictor must be fresh, and both must outlive this. Call
// encode() with blocks of any size, then finish() once; the payload does
// not depend on where blocks were cut.
template <model::Predictor P>
class BitwiseEncoder {
public:
    BitwiseEncoder(P& predictor, Bytes& output) noexcept
        : predictor_(&predictor), output_(&output), encoder_(output) {}

    // Codes all but the last of `bytes`: a Prefetching predictor gets each
    // byte with the one after, so the last waits for the next block.
    void encode(ByteView bytes) {
        if (bytes.empty()) return;
        // Reserve a little more than the input so growth is rare: random
        // input grows by about one percent.
        output_->reserve(output_->size() + bytes.size() + (bytes.size() / 64) + 16);
        if (waiting_.has_value()) {
            const std::array<std::uint8_t, 2> waiting_and_next{*waiting_, bytes.front()};
            code(waiting_and_next, 1);
        }
        code(bytes, bytes.size() - 1);
        waiting_ = bytes.back();
    }

    // Codes the byte still waiting, without the one after it as a hint, so
    // that the predictor has seen every byte given. More may follow.
    void catch_up() {
        if (!waiting_.has_value()) return;
        const std::array<std::uint8_t, 1> last{*waiting_};
        code(last, 1);
        waiting_.reset();
    }

    // Codes the byte still waiting, then the coder's four flush bytes.
    void finish() {
        catch_up();
        encoder_.finish();
    }

private:
    // Codes the first `count` of `bytes`, each with the byte after it as the
    // hint. Coded inline rather than in a helper, for speed: under MSVC a
    // call per byte cost about 2%.
    void code(ByteView bytes, std::size_t count) {
        P& predictor = *predictor_;
        for (std::size_t i = 0; i < count; ++i) {
            if constexpr (model::Prefetching<P>) {
                if (i + 1 < bytes.size()) predictor.prefetch_after(bytes[i], bytes[i + 1]);
            }
            const std::uint8_t byte = bytes[i];
            if constexpr (model::Flagging<P>) {
                if (predictor.offer_flag()) {
                    const int hit = byte == predictor.guess() ? 1 : 0;
                    encoder_.encode(hit, predictor.predict_flag());
                    predictor.update_flag(hit);
                    if (hit != 0) continue;
                }
            }
            for (int shift = 7; shift >= 0; --shift) {
                const int bit = (byte >> shift) & 1;
                const std::uint32_t p12 = predictor.predict();
                const std::optional<int> forced = detail::forced_bit(predictor);
                assert(!forced.has_value() || *forced == bit);
                if (!forced.has_value()) encoder_.encode(bit, p12);
                predictor.update(bit);
            }
        }
    }

    P* predictor_;                         // not owned
    Bytes* output_;                        // not owned
    coder::Encoder encoder_;               // appends to *output_
    std::optional<std::uint8_t> waiting_;  // the last byte given, not yet coded
};

// A BitwiseEncoder as a sink: codes what it is given and hands the payload
// on to `output` a block at a time. Call finish() after the last write.
template <model::Predictor P>
class BitwiseSink final : public ByteSink {
public:
    BitwiseSink(P& predictor, ByteSink& output)
        : payload_(output, kBlockBytes), encoder_(predictor, payload_.block()) {}

    void write(ByteView bytes) override {
        encoder_.encode(bytes);
        bytes_ += bytes.size();
        payload_.pass_on();
    }

    // As BitwiseEncoder's.
    void catch_up() {
        encoder_.catch_up();
    }

    void finish() {
        encoder_.finish();
        payload_.flush();
    }

    // How many bytes it has been given.
    [[nodiscard]] std::uint64_t bytes() const noexcept {
        return bytes_;
    }

private:
    OutputBlocks payload_;
    BitwiseEncoder<P> encoder_;  // appends to payload_.block()
    std::uint64_t bytes_ = 0;
};

// Appends the payload for `input` to `output`, coded with `predictor`, which
// must be freshly constructed.
template <model::Predictor P>
void encode_bitwise(P& predictor, ByteView input, Bytes& output) {
    BitwiseEncoder<P> encoder(predictor, output);
    encoder.encode(input);
    encoder.finish();
}

// The same, with a default-constructed predictor.
template <model::Predictor P>
    requires std::default_initializable<P>
void encode_bitwise(ByteView input, Bytes& output) {
    P predictor;
    encode_bitwise(predictor, input, output);
}

// Decodes `size` bytes from `payload` with `predictor`, a block at a time,
// as a source. The predictor must be fresh, built as the encoder's was, and
// it and the payload must outlive this. Read to the end, then call finish().
//
// The archive is untrusted, so this throws cpress::Error unless:
//   1. size is at most kMaxExpansionFor<P> times the payload, so work is
//      bounded by input; checked at construction and after every byte;
//   2. the decoder never reads past the payload;
//   3. the payload is consumed exactly (finish()).
// It allocates nothing after construction.
//
// A damaged payload cannot be told from a valid one before it ends: random
// bytes decode to what the model expects, so a header claiming a large
// size costs a decode up to the payload's end before rule 2 stops it.
template <model::Predictor P>
class BitwiseDecoder final : public ByteSource {
public:
    // A byte is at most a flag and eight bits: nine decisions.
    static constexpr std::size_t kMostPayloadBytesPerByte = 9 * coder::kMostBytesPerDecision;

    // `block_bytes` is for tests, to put the payload's block edges anywhere;
    // it changes nothing decoded.
    BitwiseDecoder(P& predictor, ByteSource& payload, std::uint64_t payload_size,
                   std::uint64_t size, std::size_t block_bytes = kBlockBytes)
        : predictor_(&predictor),
          left_(checked_size(size, payload_size)),
          payload_(payload, payload_size, kMostPayloadBytesPerByte, block_bytes),
          decoder_(payload_.bytes()) {}

    // How many bytes are still to be decoded.
    [[nodiscard]] std::uint64_t left() const noexcept {
        return left_;
    }

    // Decodes as many bytes as fit in `buffer` or are left, into it, and
    // returns how many.
    std::size_t read(std::span<std::uint8_t> buffer) override {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), left_));
        P& predictor = *predictor_;
        for (std::size_t i = 0; i < count; ++i) {
            // Rule 1 for what is left: the bytes still to decode must fit the
            // payload still to read plus the kCodeBytes the decoder holds.
            const std::uint64_t payload_left =
                payload_.size() - decoder_.consumed() + coder::kCodeBytes;
            detail::require_within_expansion(left_ - i, payload_left, kMaxExpansionFor<P>);

            payload_.top_up(decoder_);
            if constexpr (model::Prefetching<P>) predictor.prefetch_from_match();
            const std::uint8_t byte = detail::decode_byte(predictor, decoder_);
            if (decoder_.overrun()) {
                throw Error("corrupt archive: payload ended before the data did");
            }
            buffer[i] = byte;
        }
        left_ -= count;
        return count;
    }

    // Rules 2 and 3, once everything is decoded.
    void finish() const {
        assert(left_ == 0);
        // Also catches an empty or short payload when there is nothing to
        // decode.
        if (decoder_.overrun()) {
            throw Error("corrupt archive: payload is shorter than the coder's header");
        }
        if (decoder_.consumed() != payload_.size()) {
            throw Error("corrupt archive: payload has bytes left over");
        }
    }

private:
    // Rule 1, before anything is read.
    static std::uint64_t checked_size(std::uint64_t size, std::uint64_t payload_size) {
        detail::require_within_expansion(size, payload_size, kMaxExpansionFor<P>);
        return size;
    }

    P* predictor_;  // not owned
    std::uint64_t left_;
    PayloadWindow payload_;
    coder::Decoder decoder_;  // reads payload_.bytes(), then what top_up() hands it
};

// Appends `original_size` bytes decoded from `payload` with a fresh
// `predictor` to `output`, by BitwiseDecoder's rules.
template <model::Predictor P>
void decode_bitwise(P& predictor, ByteView payload, std::uint64_t original_size, Bytes& output) {
    SpanSource source(payload);
    BitwiseDecoder<P> decoder(predictor, source, payload.size(), original_size);

    // original_size is only a claim: reserve no more than kReserveExpansion
    // times the payload, and grow as data really is decoded.
    const std::uint64_t reserve_limit =
        detail::saturating_multiply(payload.size(), kReserveExpansion);
    output.reserve(output.size() +
                   static_cast<std::size_t>(std::min(original_size, reserve_limit)));

    // Decode into `block`, then append, so `output` holds only bytes really
    // decoded if a corrupt payload stops part way. Rule 1 passed, so the
    // block is never empty while there is something to decode.
    Bytes block(static_cast<std::size_t>(
        std::min({original_size, reserve_limit, std::uint64_t{kBlockBytes}})));
    while (decoder.left() > 0) {
        const std::size_t count = decoder.read(block);
        output.insert(output.end(), block.begin(),
                      block.begin() + static_cast<std::ptrdiff_t>(count));
    }
    decoder.finish();
}

// The same, with a default-constructed predictor.
template <model::Predictor P>
    requires std::default_initializable<P>
void decode_bitwise(ByteView payload, std::uint64_t original_size, Bytes& output) {
    P predictor;
    decode_bitwise(predictor, payload, original_size, output);
}

}  // namespace cpress::codec
