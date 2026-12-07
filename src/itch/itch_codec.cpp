#include "itch/itch_codec.hpp"

#include "codec/buffer_stream.hpp"
#include "codec/levelled.hpp"
#include "codec/messages.hpp"
#include "itch/message_model.hpp"
#include "itch/order_table.hpp"

#include <array>
#include <atomic>
#include <cstdint>

namespace cpress::itch {
namespace {

// The orders evicted by every finished compression; see order_table.hpp.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a counter for the benchmark.
std::atomic<std::uint64_t> g_evictions_recorded{0};

}  // namespace

std::uint64_t evictions_recorded() noexcept {
    return g_evictions_recorded.load();
}

void encode_stream(ByteSource& input, std::uint64_t size, ByteSink& output) {
    const int level = MessageModel::level_for_size(size);
    auto model = codec::make_levelled_model<MessageModel, kCodecName>(level);
    const std::array<std::uint8_t, codec::kLevelBytes> level_byte{static_cast<std::uint8_t>(level)};
    output.write(level_byte);
    static_cast<void>(codec::encode_messages(model, input, output));
    g_evictions_recorded += model.evictions();
}

// The rest of the payload is held to the rules of codec::decode_messages.
void decode_stream(ByteSource& payload, std::uint64_t payload_size, std::uint64_t original_size,
                   ByteSink& output) {
    std::array<std::uint8_t, codec::kLevelBytes> head_bytes{};
    const int level = codec::level_of<MessageModel, kCodecName>(
        codec::read_head(payload, payload_size, head_bytes));
    auto model = codec::make_levelled_model<MessageModel, kCodecName>(level);
    codec::decode_messages(model, payload, payload_size - codec::kLevelBytes, original_size,
                           output);
}

void encode(ByteView input, Bytes& output) {
    codec::SpanSource source(input);
    codec::VectorSink sink(output);
    encode_stream(source, input.size(), sink);
}

// Memory follows the bytes actually decoded: the vector grows as the
// decoder hands them over, a block at a time.
void decode(ByteView payload, std::uint64_t original_size, Bytes& output) {
    codec::SpanSource source(payload);
    codec::VectorSink sink(output);
    decode_stream(source, payload.size(), original_size, sink);
}

}  // namespace cpress::itch
