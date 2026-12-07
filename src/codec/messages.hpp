// The message codec driver: runs a MessageModel over an input, a message at
// a time, both ways. It owns framing, the escape and the size rules; the
// model owns what a message means.
//
// At each position the next thing is a message, if itch::framed_message_at()
// says so (coded: its type, then the message, without the length prefix,
// which the type implies), or else one byte (coded: the escape type, then
// the byte). So any input round-trips; non-ITCH bytes just compress badly.
//
// Both directions stream, a block at a time. The payload is the coder's
// output and its four flush bytes; the level byte before it belongs to the
// codec (itch/itch_codec.cpp).
#pragma once

#include "codec/bitwise.hpp"
#include "codec/buffer_stream.hpp"
#include "codec/input_window.hpp"
#include "codec/payload_window.hpp"
#include "codec/two_way.hpp"
#include "coder/arithmetic_coder.hpp"
#include "cpress/cpress.hpp"
#include "cpress/stream.hpp"
#include "itch/market.hpp"
#include "itch/message_model.hpp"
#include "itch/schema.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace cpress::codec {

namespace detail {

// The most output bytes one coded bit can stand for: the largest ratio,
// over every type and the escape, of a message's bytes to its fewest bits.
struct BytesPerBit {
    std::uint64_t bytes;
    std::uint64_t bits;
};

[[nodiscard]] constexpr BytesPerBit most_bytes_per_coded_bit() noexcept {
    BytesPerBit most{.bytes = 1, .bits = itch::MessageModel::kEscapedByteBits};
    for (const itch::MessageLayout& layout : itch::kLayouts) {
        const BytesPerBit ratio{
            .bytes = itch::kLengthPrefixBytes + layout.length,
            .bits = static_cast<std::uint64_t>(itch::MessageModel::min_coded_bits(layout))};
        if (ratio.bytes * most.bits > most.bytes * ratio.bits) most = ratio;
    }
    return most;
}

inline constexpr BytesPerBit kMostBytesPerCodedBit = most_bytes_per_coded_bit();

// Set by an order executed message (E): 33 bytes from 32 coded bits when
// every field is as expected.
static_assert(kMostBytesPerCodedBit.bytes == 33 && kMostBytesPerCodedBit.bits == 32);

}  // namespace detail

// How many output bytes a payload byte can stand for. kMaxExpansion assumes
// 8 coded bits per byte; this codec can spend fewer. Holds from any point
// in a stream.
inline constexpr std::uint64_t kMaxMessageExpansion =
    ((8 * kMaxExpansion * detail::kMostBytesPerCodedBit.bytes) +
     detail::kMostBytesPerCodedBit.bits - 1) /
    detail::kMostBytesPerCodedBit.bits;

// The most decisions one message can code, for the decoder's PayloadWindow:
// a few hundred for the longest; message_model_test.cpp holds every type to
// a quarter of this.
inline constexpr std::size_t kMostDecisionsPerMessage = 4096;

// The block size is a parameter only so tests can move block edges; it
// changes no byte written.

// Writes the payload for what `input` has left, coded with a fresh `model`.
// Returns how many bytes the input held.
inline std::uint64_t encode_messages(itch::MessageModel& model, ByteSource& input, ByteSink& output,
                                     std::size_t block_bytes = kBlockBytes) {
    detail::InputWindow window(input, block_bytes, itch::kMaxFramedBytes);
    OutputBlocks coded(output, block_bytes);
    EncodingCoder coder(coded.block());
    std::array<std::uint8_t, itch::kMaxMessageBytes> message{};
    std::uint64_t size = 0;

    for (ByteView ahead = window.ahead(); !ahead.empty(); ahead = window.ahead()) {
        std::size_t taken = 1;
        if (const itch::MessageLayout* layout = itch::framed_message_at(ahead)) {
            // The model takes a message it may write to; this one it only
            // reads, but the copy keeps one signature for both directions.
            const std::span<std::uint8_t> body(message.data(), layout->length);
            std::memcpy(body.data(), ahead.data() + itch::kLengthPrefixBytes, body.size());
            static_cast<void>(model.code_type(coder, body[0]));
            // False only for decoded data.
            static_cast<void>(model.code_message(coder, body));
            taken = itch::kLengthPrefixBytes + body.size();
        } else {
            static_cast<void>(model.code_type(coder, itch::Market::kEscape));
            static_cast<void>(model.code_escaped_byte(coder, ahead[0]));
        }
        window.advance(taken);
        size += taken;
        coded.pass_on();
    }
    coder.finish();
    coded.flush();
    return size;
}

// Writes `original_size` bytes decoded with a fresh `model`, built as the
// encoder's was. The archive is untrusted, so this throws cpress::Error
// unless:
//   1. every decoded type is the escape or an ITCH type;
//   2. a decoded message fits in what is left of original_size;
//   3. the model accepts every decoded message;
//   4. original_size is at most kMaxMessageExpansion times the payload,
//      on entry and after every message;
//   5. the decoder never reads past the payload, and consumes it exactly.
// Memory does not depend on the sizes.
inline void decode_messages(itch::MessageModel& model, ByteSource& payload,
                            std::uint64_t payload_size, std::uint64_t original_size,
                            ByteSink& output, std::size_t block_bytes = kBlockBytes) {
    detail::require_within_expansion(original_size, payload_size, kMaxMessageExpansion);

    PayloadWindow window(payload, payload_size,
                         kMostDecisionsPerMessage * coder::kMostBytesPerDecision, block_bytes);
    DecodingCoder coder(window.bytes());
    OutputBlocks decoded(output, block_bytes);
    std::uint64_t produced = 0;
    while (produced < original_size) {
        const std::uint64_t payload_left = payload_size - coder.consumed() + coder::kCodeBytes;
        detail::require_within_expansion(original_size - produced, payload_left,
                                         kMaxMessageExpansion);

        window.top_up(coder);
        Bytes& block = decoded.block();
        const std::uint32_t type = model.code_type(coder, 0);
        if (type == itch::Market::kEscape) {
            block.push_back(static_cast<std::uint8_t>(model.code_escaped_byte(coder, 0)));
            produced += 1;
        } else {
            // A byte symbol: any value up to 255 can come back.
            const itch::MessageLayout* layout = itch::layout_of(static_cast<std::uint8_t>(type));
            if (layout == nullptr) {
                throw Error("corrupt archive: a message of no ITCH type");
            }
            const std::size_t framed = itch::kLengthPrefixBytes + layout->length;
            if (framed > original_size - produced) {
                throw Error("corrupt archive: a message runs past the end of the data");
            }
            const std::size_t start = block.size();
            block.resize(start + framed);
            const std::span<std::uint8_t> prefix(&block[start], itch::kLengthPrefixBytes);
            const std::span<std::uint8_t> body(&block[start + itch::kLengthPrefixBytes],
                                               layout->length);
            itch::store_big_endian(prefix, layout->length);
            body[0] = static_cast<std::uint8_t>(type);
            if (!model.code_message(coder, body)) {
                throw Error("corrupt archive: a message no encoder writes");
            }
            produced += framed;
        }
        if (coder.overrun()) {
            throw Error("corrupt archive: payload ended before the data did");
        }
        decoded.pass_on();
    }
    decoded.flush();

    // Also catches an empty or short payload when there is nothing to decode.
    if (coder.overrun()) {
        throw Error("corrupt archive: payload is shorter than the coder's header");
    }
    if (coder.consumed() != payload_size) {
        throw Error("corrupt archive: payload has bytes left over");
    }
}

}  // namespace cpress::codec
