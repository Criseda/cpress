// The framing of the codecs whose model has a memory level, 2 to 9: the
// payload starts with the level byte. The encoder chooses it from the input
// size; the decoder takes whatever the archive states, checked. Written once
// for every such model; a codec names its model, and its name for messages.
// Below it, the word codecs' framing, which adds the word transform.
//
// One header, not two, for the benchmark's zip: a second file cost it 718
// bytes (stage-12.md, 12d).
#pragma once

#include "codec/bitwise.hpp"
#include "codec/buffer_stream.hpp"
#include "cpress/cpress.hpp"
#include "cpress/stream.hpp"
#include "little_endian.hpp"
#include "model/predictor.hpp"
#include "text/word_transform.hpp"

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <new>
#include <span>
#include <string>
#include <string_view>

namespace cpress::codec {

// The level byte at the head of the payload.
inline constexpr std::size_t kLevelBytes = 1;

// What the level functions need of a model: that it is constructed from a
// level, the limits on that level, and the two functions of it.
template <typename Model>
concept Levelled = std::constructible_from<Model, int> && requires(std::uint64_t size, int level) {
    { Model::kMinLevel } -> std::convertible_to<int>;
    { Model::kMaxLevel } -> std::convertible_to<int>;
    { Model::level_for_size(size) } -> std::same_as<int>;
    { Model::memory_bytes(level) } -> std::same_as<std::uint64_t>;
};

// A levelled model the bitwise driver can run.
template <typename Model>
concept LevelledModel = model::Predictor<Model> && Levelled<Model>;

// Constructs the model. Its tables are sized by a field of the archive, so
// running out of memory is reported as an Error (docs/style.md, Errors).
template <Levelled Model, const std::string_view& Name>
Model make_levelled_model(int level) {
    try {
        return Model(level);
    } catch (const std::bad_alloc&) {
        constexpr std::uint64_t kMiB = std::uint64_t{1024} * 1024;
        throw Error("not enough memory for " + std::string(Name) + " at level " +
                    std::to_string(level) + ": its tables need " +
                    std::to_string(Model::memory_bytes(level) / kMiB) + " MiB");
    }
}

template <LevelledModel Model, const std::string_view& Name>
void levelled_encode(ByteView input, Bytes& output) {
    const int level = Model::level_for_size(input.size());
    auto predictor = make_levelled_model<Model, Name>(level);
    output.push_back(static_cast<std::uint8_t>(level));
    encode_bitwise(predictor, input, output);
}

// The level a payload states, untrusted: checked against the model's limits
// before anything is constructed.
template <Levelled Model, const std::string_view& Name>
int level_of(ByteView payload) {
    if (payload.empty()) {
        throw Error("corrupt archive: " + std::string(Name) + " payload has no level byte");
    }
    const int level = payload.front();
    if (level < Model::kMinLevel || level > Model::kMaxLevel) {
        throw Error("corrupt archive: " + std::string(Name) + " level " + std::to_string(level) +
                    " is outside " + std::to_string(Model::kMinLevel) + " to " +
                    std::to_string(Model::kMaxLevel));
    }
    return level;
}

// The rest of the payload is held to the rules of decode_bitwise.
template <LevelledModel Model, const std::string_view& Name>
void levelled_decode(ByteView payload, std::uint64_t original_size, Bytes& output) {
    auto predictor = make_levelled_model<Model, Name>(level_of<Model, Name>(payload));
    decode_bitwise(predictor, payload.subspan(kLevelBytes), original_size, output);
}

// The word codecs, 5 to 9 (10 is codec/segments.hpp's): the word transform (text/word_transform.hpp),
// then the model on its stream. The payload is the level, the stream's size
// (8 bytes), then the coded stream. All untrusted: the level is checked, the
// size is held to the original size here and to the payload by
// BitwiseDecoder, and text::inverse holds the stream to the original size.
//
// Both directions stream, holding only the model. The encoder reads its
// input three times: to choose the dictionary, to measure the stream, and
// to code it.
inline constexpr std::size_t kStreamSizeBytes = 8;

// What a word codec's payload starts with. Untrusted: the level is checked,
// the size only against the most the caller can have.
struct StreamHead {
    static constexpr std::size_t kBytes = kLevelBytes + kStreamSizeBytes;
    int level;
    std::uint64_t stream_size;
};

inline void write_stream_head(const StreamHead& head, ByteSink& output) {
    std::array<std::uint8_t, StreamHead::kBytes> bytes{static_cast<std::uint8_t>(head.level)};
    cpress::detail::store_little_endian(std::span(bytes).subspan(kLevelBytes), head.stream_size);
    output.write(bytes);
}

// Reads it from the start of `payload`.
template <Levelled Model, const std::string_view& Name>
StreamHead read_stream_head(ByteSource& payload, std::uint64_t payload_size,
                            std::uint64_t most_stream_bytes) {
    std::array<std::uint8_t, StreamHead::kBytes> bytes{};
    const ByteView head = read_head(payload, payload_size, bytes);
    const int level = level_of<Model, Name>(head);
    if (head.size() < bytes.size()) {
        throw Error("corrupt archive: " + std::string(Name) +
                    " payload ends inside the stream size");
    }
    const std::uint64_t size =
        cpress::detail::load_little_endian(head.subspan(kLevelBytes, kStreamSizeBytes));
    if (size > most_stream_bytes) {
        throw Error("corrupt archive: " + std::string(Name) +
                    " stream is larger than any of the original size");
    }
    return {.level = level, .stream_size = size};
}

// Counts what it is given and keeps none of it.
class CountingSink final : public ByteSink {
public:
    void write(ByteView bytes) override {
        bytes_ += bytes.size();
    }

    [[nodiscard]] std::uint64_t bytes() const noexcept {
        return bytes_;
    }

private:
    std::uint64_t bytes_ = 0;
};

[[noreturn]] inline void throw_changed_input() {
    throw Error("the input changed while it was being read");
}

// Every read must give `size` bytes, and the third the stream the second
// measured; otherwise the input changed between them.
template <LevelledModel Model, const std::string_view& Name>
void words_encode_stream(ByteSource& input, std::uint64_t size, ByteSink& output) {
    const text::Dictionary dictionary(input);
    input.rewind();
    CountingSink measured;
    if (dictionary.forward(input, measured) != size) throw_changed_input();
    const std::uint64_t stream_size = measured.bytes();
    input.rewind();

    const int level = Model::level_for_size(stream_size);
    auto predictor = make_levelled_model<Model, Name>(level);
    write_stream_head({.level = level, .stream_size = stream_size}, output);
    BitwiseSink coded(predictor, output);
    if (dictionary.forward(input, coded) != size) throw_changed_input();
    if (coded.bytes() != stream_size) throw_changed_input();
    coded.finish();
}

template <LevelledModel Model, const std::string_view& Name>
void words_decode_stream(ByteSource& payload, std::uint64_t payload_size,
                         std::uint64_t original_size, ByteSink& output) {
    const StreamHead head =
        read_stream_head<Model, Name>(payload, payload_size, text::max_stream_size(original_size));
    auto predictor = make_levelled_model<Model, Name>(head.level);
    BitwiseDecoder stream(predictor, payload, payload_size - StreamHead::kBytes, head.stream_size);
    text::inverse(stream, original_size, output);
    stream.finish();
}

// The same two on whole buffers.
template <LevelledModel Model, const std::string_view& Name>
void words_encode(ByteView input, Bytes& output) {
    SpanSource source(input);
    VectorSink sink(output);
    words_encode_stream<Model, Name>(source, input.size(), sink);
}

// Memory follows the bytes actually decoded: the vector grows as the
// inverse transform hands them over, a block at a time.
template <LevelledModel Model, const std::string_view& Name>
void words_decode(ByteView payload, std::uint64_t original_size, Bytes& output) {
    SpanSource source(payload);
    VectorSink sink(output);
    words_decode_stream<Model, Name>(source, payload.size(), original_size, sink);
}

}  // namespace cpress::codec
