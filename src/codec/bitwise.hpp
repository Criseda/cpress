// The bitwise codec driver: runs any Predictor through the arithmetic coder,
// one bit at a time, most significant bit of each byte first.
//
// BitwiseEncoder and BitwiseDecoder are the only place the two directions
// are paired. Model code is written once, as a Predictor, and both
// directions call it identically; that is what keeps the decoder in step
// with the encoder.
//
// A Prefetching predictor also gets a hint before each byte, in the same
// place in both loops: the encoder, which has the input, gives it the byte
// and the one after; the decoder, which has not decoded them yet, asks it to
// guess. That is why compressing is the faster direction for such a model.
// The decoder also says, after each bit, how much of the byte it knows,
// which narrows what the model must fetch; the encoder knew it all along.
//
// A Flagging predictor may code a byte as one decision instead of eight:
// before the byte it may offer a flag, "the byte is my guess", which is
// coded like a bit. If the flag hits, the byte is done. If not, the bits
// follow, and any bit the predictor knows already (forced_bit()) is
// predicted and learned but not coded. The body of BitwiseEncoder's loop
// and decode_byte() do this, and mirror each other line by line.
//
// The driver works a block at a time, so that a codec can stream:
// BitwiseEncoder takes the input in blocks, and BitwiseDecoder reads its
// payload in blocks and gives the output in blocks, as a ByteSource.
// encode_bitwise and decode_bitwise run them on whole buffers. Each of
// those comes in two forms. One takes a predictor the caller has
// constructed, for models that need arguments; it must be fresh, never
// used before. The other constructs a predictor that needs none and calls
// the first.
//
// Payload layout: the arithmetic coder's output, then its four flush bytes.
// There is no length field; the byte count in the container header says how
// many bytes to decode, and the payload must be consumed exactly.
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
// payload byte can stand for at most about 2,840 output bytes. 4096 is a safe
// ceiling; see BitwiseDecoder.
//
// The bound holds from any point in a stream, not only its start: the output
// still to come is at most kMaxExpansion times the payload still to be read
// plus the coder::kCodeBytes the decoder already holds. No valid archive can
// break it, so checking it never rejects one.
inline constexpr std::uint64_t kMaxExpansion = 4096;

// A Flagging predictor can code a byte as one decision, its flag, where
// another spends eight, so a payload byte can stand for eight times as many
// output bytes: about 22,700. Its ceiling is eight times as high.
inline constexpr std::uint64_t kMaxFlaggedExpansion = 8 * kMaxExpansion;

// The ceiling for a payload coded with P.
template <model::Predictor P>
inline constexpr std::uint64_t kMaxExpansionFor =
    model::Flagging<P> ? kMaxFlaggedExpansion : kMaxExpansion;

// How much output decode_bitwise reserves ahead, as a multiple of the payload
// size. kMaxExpansion bounds what an archive may claim; this bounds what is
// allocated on the strength of the claim alone. Output beyond it is paid for
// by vector growth, as it is actually decoded.
inline constexpr std::uint64_t kReserveExpansion = 8;

namespace detail {

// a * b, or the largest representable value if the product would overflow.
[[nodiscard]] constexpr std::uint64_t saturating_multiply(std::uint64_t a,
                                                          std::uint64_t b) noexcept {
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    return (b != 0 && a > kMax / b) ? kMax : a * b;
}

// Throws unless `output_bytes` of output could come from `payload_bytes` of
// payload, at most `max_expansion` bytes for each: kMaxExpansionFor<P> for the
// codecs here, and a ceiling of its own for a codec that codes otherwise.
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

// Codes bytes with `predictor`, a block at a time, and appends the payload
// to `output`. The predictor must be freshly constructed, and both must
// outlive this. Give it the input with encode(), in blocks of any size, in
// order, then call finish() once; the payload does not depend on where the
// blocks were cut.
template <model::Predictor P>
class BitwiseEncoder {
public:
    BitwiseEncoder(P& predictor, Bytes& output) noexcept
        : predictor_(&predictor), output_(&output), encoder_(output) {}

    // Codes `bytes`, the next of the input, all but the last of them. A
    // Prefetching predictor is given each byte with the one after it, so
    // the last waits for the first of the next block, or for finish().
    void encode(ByteView bytes) {
        if (bytes.empty()) return;
        // The coder appends to a vector, which can allocate. Reserve a little
        // more than the input so growth is rare: a compressible input needs
        // less, and random input grows by about one percent.
        output_->reserve(output_->size() + bytes.size() + (bytes.size() / 64) + 16);
        if (waiting_.has_value()) {
            const std::array<std::uint8_t, 2> waiting_and_next{*waiting_, bytes.front()};
            code(waiting_and_next, 1);
        }
        code(bytes, bytes.size() - 1);
        waiting_ = bytes.back();
    }

    // Codes the byte still waiting, which has none after it, then the
    // coder's four flush bytes.
    void finish() {
        if (waiting_.has_value()) {
            const std::array<std::uint8_t, 1> last{*waiting_};
            code(last, 1);
        }
        encoder_.finish();
    }

private:
    // Codes the first `count` of `bytes`, each with the byte after it in
    // `bytes`, if there is one, as the prefetch hint.
    //
    // Each byte is coded here, not in a helper beside decode_byte(): under
    // MSVC a call per byte made mix9 about 2% slower compressing
    // (docs/stages/stage-8.md, section 4).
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

// Decodes `size` bytes from the `payload_size` bytes of `payload` with
// `predictor`, a block at a time: the bytes BitwiseEncoder coded, as a
// source. The payload is read a block at a time too, between bytes
// (PayloadWindow). The predictor must be freshly constructed, as the
// encoder's was and with the same arguments, and it and the payload must
// outlive this. Read it to its end, then call finish().
//
// Everything here comes from an untrusted archive, so it throws
// cpress::Error unless:
//   1. size is at most kMaxExpansionFor<P> times the payload size, which
//      bounds the work by the size of the input. This holds on
//      construction and for what is left after every byte;
//   2. the decoder never reads past the payload (checked once per byte);
//   3. the decoder consumes the payload exactly, so an appended byte is
//      noticed (checked by finish()).
// It allocates nothing after construction: each byte goes where the reader
// asks. Errors are thrown here, never from inside the coder or the model.
//
// What these rules cannot do is tell a damaged payload from a compressed
// one before it ends. Random bytes decode to a sample of what the model
// expects, and an adaptive model then learns from its own sample and grows
// confident: to the order-0 model they read as data compressed about twenty
// times over. A header that claims that much or more, short of the ceiling,
// costs a decode of everything the payload yields before rule 2 rejects it.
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
            // Rule 1 for what is left: the bytes still to decode must fit in
            // the payload still to read, plus the kCodeBytes the decoder
            // holds. A claim at the ceiling fails here as soon as the
            // payload is spent any faster than the ceiling allows, which is
            // within a few bytes.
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

// Appends `original_size` bytes decoded from `payload` with `predictor`,
// which must be freshly constructed, to `output`, by the rules of
// BitwiseDecoder.
template <model::Predictor P>
void decode_bitwise(P& predictor, ByteView payload, std::uint64_t original_size, Bytes& output) {
    SpanSource source(payload);
    BitwiseDecoder<P> decoder(predictor, source, payload.size(), original_size);

    // original_size is still only a claim: a corrupt header can pass rule 1
    // and ask for kMaxExpansionFor<P> times the payload. Reserve no more
    // than kReserveExpansion times it, and let the vector grow as the data
    // really is decoded.
    const std::uint64_t reserve_limit =
        detail::saturating_multiply(payload.size(), kReserveExpansion);
    output.reserve(output.size() +
                   static_cast<std::size_t>(std::min(original_size, reserve_limit)));

    // Each block is decoded into `block` and then appended, so that `output`
    // holds only bytes really decoded, also when a corrupt payload stops
    // the decoder part of the way through. Rule 1 has passed, so a payload
    // of at least one byte stands behind any claim, and the block is never
    // empty while there is something to decode.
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
