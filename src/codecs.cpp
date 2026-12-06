// The codec registry: every codec cpress knows, by id and name, and the
// functions that run each one on whole buffers or as a stream.
#include "codec/bitwise.hpp"
#include "codec/buffer_stream.hpp"
#include "cpress/cpress.hpp"
#include "cpress/stream.hpp"
#include "little_endian.hpp"
#include "model/mix9.hpp"
#include "text/word_transform.hpp"

// CPRESS_TEXT_ONLY builds without codecs 1, 2 and 4, whose sources are
// their own: order0.hpp, mix6.hpp, and src/itch/ with codec/messages.hpp
// and codec/two_way.hpp. Every other codec needs only what codec 9 does. It
// is for the decompressor sent to the Large Text Compression Benchmark,
// which counts the size of its zipped source (docs/stages/stage-11.md);
// every other build has every codec.
#ifndef CPRESS_TEXT_ONLY
#include "codec/messages.hpp"
#include "itch/message_model.hpp"
#include "itch/order_table.hpp"
#include "model/mix6.hpp"
#include "model/order0.hpp"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <new>
#include <span>
#include <string>
#include <string_view>

namespace cpress {
namespace {

// Codec 0: stored. No compression. It exists so the container, CLI, tests
// and benchmark runner can be proven end to end before any model is written.
void stored_encode(ByteView input, Bytes& output) {
    output.reserve(output.size() + input.size());
    output.insert(output.end(), input.begin(), input.end());
}

void stored_decode(ByteView payload, std::uint64_t original_size, Bytes& output) {
    if (payload.size() != original_size) {
        throw Error("corrupt archive: stored payload size does not match the header");
    }
    output.insert(output.end(), payload.begin(), payload.end());
}

// Codecs 2 to 8: models with a memory level. The payload starts with one byte,
// the level, then what the codec's driver writes. The encoder chooses the level
// from the input size; the decoder uses whatever level the archive states,
// so it never needs to know how the encoder chose. That choice is the only
// difference between the two directions.
//
// The functions below are written once for every such model, so the rules
// for the level byte exist once. `Name` is the codec's name, for messages.

// The level byte at the head of the payload.
constexpr std::size_t kLevelBytes = 1;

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

// Constructs the model. Its tables are the one allocation sized by a field
// of the archive (see docs/style.md, Errors), so running out of memory for
// them is reported as an Error, like any other archive that cannot be read.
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
    codec::encode_bitwise(predictor, input, output);
}

// The level a payload states. It is untrusted: it is checked against the
// compile-time limits before anything is constructed. Any level within
// them is accepted, whatever the original size.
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

// The rest of the payload is held to the rules of codec::decode_bitwise.
template <LevelledModel Model, const std::string_view& Name>
void levelled_decode(ByteView payload, std::uint64_t original_size, Bytes& output) {
    auto predictor = make_levelled_model<Model, Name>(level_of<Model, Name>(payload));
    codec::decode_bitwise(predictor, payload.subspan(kLevelBytes), original_size, output);
}

// Codec 3: bit histories, a match model, word contexts and two APMs.
constexpr std::string_view kMix9Name = "mix9";

#ifndef CPRESS_TEXT_ONLY
// Codec 2: orders 1 to 6, mixed.
constexpr std::string_view kMix6Name = "mix6";

// Codec 4: ITCH 5.0 messages, field by field against an order table. It
// streams: its benchmark is a file of 8.25 GB.
constexpr std::string_view kItchName = "itch";

// The orders evicted by every finished compression; see order_table.hpp.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a counter for the benchmark.
std::atomic<std::uint64_t> g_evictions_recorded{0};

void itch_encode_stream(ByteSource& input, std::uint64_t size, ByteSink& output) {
    const int level = itch::MessageModel::level_for_size(size);
    auto model = make_levelled_model<itch::MessageModel, kItchName>(level);
    const std::array<std::uint8_t, kLevelBytes> level_byte{static_cast<std::uint8_t>(level)};
    output.write(level_byte);
    static_cast<void>(codec::encode_messages(model, input, output));
    g_evictions_recorded += model.evictions();
}

// The rest of the payload is held to the rules of codec::decode_messages.
void itch_decode_stream(ByteSource& payload, std::uint64_t payload_size,
                        std::uint64_t original_size, ByteSink& output) {
    std::array<std::uint8_t, kLevelBytes> head_bytes{};
    const int level = level_of<itch::MessageModel, kItchName>(
        codec::read_head(payload, payload_size, head_bytes));
    auto model = make_levelled_model<itch::MessageModel, kItchName>(level);
    codec::decode_messages(model, payload, payload_size - kLevelBytes, original_size, output);
}

// The same two on whole buffers.
void itch_encode(ByteView input, Bytes& output) {
    codec::SpanSource source(input);
    codec::VectorSink sink(output);
    itch_encode_stream(source, input.size(), sink);
}

// Memory follows the bytes actually decoded: the vector grows as the
// decoder hands them over, a block at a time.
void itch_decode(ByteView payload, std::uint64_t original_size, Bytes& output) {
    codec::SpanSource source(payload);
    codec::VectorSink sink(output);
    itch_decode_stream(source, payload.size(), original_size, sink);
}
#endif

// Codecs 5 to 9: the word transform, then a model on the stream it
// writes: Mix10, mix9's model with an order-7 table and a level up to 25,
// for codec 5; Mix10Flag, the same with shortcuts, for codec 6; Mix11,
// that with byte classes and without order 6, for codec 7; Mix12, that
// with order 6 and a second layer of mixing, for codec 8; Mix13, that
// with run tables and a level up to 22, for codec 9. The payload is
// the model's level for the stream, the stream's size in 8 bytes,
// little-endian, then the stream as the bitwise driver codes bytes. The
// level and the size are untrusted, like everything else in it: the level
// is checked against the model's limits, BitwiseDecoder holds the size to
// the payload, and text::inverse holds the stream to the original size.
//
// Both directions stream, so that neither holds the input, the payload,
// the stream or the output: only the model. The encoder reads its input
// three times: to choose the dictionary, to learn the stream's size, which
// the level and the payload state before the stream, and to code the
// stream. The decoder reads the payload and decodes the
// stream a block at a time, into the inverse transform.
constexpr std::string_view kWordsName = "words";
constexpr std::string_view kWordsFlagName = "words2";
constexpr std::string_view kWordsClassName = "words3";
constexpr std::string_view kWordsLayerName = "words4";
constexpr std::string_view kWordsRunName = "words5";
constexpr std::size_t kStreamSizeBytes = 8;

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

[[noreturn]] void throw_changed_input() {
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
    std::array<std::uint8_t, kLevelBytes + kStreamSizeBytes> head{static_cast<std::uint8_t>(level)};
    detail::store_little_endian(std::span(head).subspan(kLevelBytes), stream_size);
    output.write(head);
    codec::BitwiseSink coded(predictor, output);
    if (dictionary.forward(input, coded) != size) throw_changed_input();
    if (coded.bytes() != stream_size) throw_changed_input();
    coded.finish();
}

template <LevelledModel Model, const std::string_view& Name>
void words_decode_stream(ByteSource& payload, std::uint64_t payload_size,
                         std::uint64_t original_size, ByteSink& output) {
    std::array<std::uint8_t, kLevelBytes + kStreamSizeBytes> head_bytes{};
    const ByteView head = codec::read_head(payload, payload_size, head_bytes);
    const int level = level_of<Model, Name>(head);
    if (head.size() < head_bytes.size()) {
        throw Error("corrupt archive: " + std::string(Name) +
                    " payload ends inside the stream size");
    }
    const std::uint64_t size =
        detail::load_little_endian(head.subspan(kLevelBytes, kStreamSizeBytes));
    auto predictor = make_levelled_model<Model, Name>(level);
    codec::BitwiseDecoder stream(predictor, payload, payload_size - head.size(), size);
    text::inverse(stream, original_size, output);
    stream.finish();
}

// The same two on whole buffers.
template <LevelledModel Model, const std::string_view& Name>
void words_encode(ByteView input, Bytes& output) {
    codec::SpanSource source(input);
    codec::VectorSink sink(output);
    words_encode_stream<Model, Name>(source, input.size(), sink);
}

// Memory follows the bytes actually decoded: the vector grows as the
// inverse transform hands them over, a block at a time.
template <LevelledModel Model, const std::string_view& Name>
void words_decode(ByteView payload, std::uint64_t original_size, Bytes& output) {
    codec::SpanSource source(payload);
    codec::VectorSink sink(output);
    words_decode_stream<Model, Name>(source, payload.size(), original_size, sink);
}

// The codec used when none is named: words5, smaller than mix9 by 13% on
// enwik9 and 3.8% on the Silesia corpus, in at most 1,460 MiB, at about
// twice mix9's time. Below about 1 MB of text mix9 is smaller, by 5% at
// 100 KB, but there that is few bytes.
constexpr std::uint8_t kDefaultCodecId = 9;

// New codecs are added here. Ids are part of the file format: never reuse
// or renumber one once an archive using it could exist.
constexpr auto kCodecs = std::to_array<Codec>({
    {.id = 0,
     .name = "stored",
     .summary = "no compression (stage 0 placeholder)",
     .encode = &stored_encode,
     .decode = &stored_decode},
#ifndef CPRESS_TEXT_ONLY
    // Codec 1: order-0 bitwise model. Frozen at v0.1: its output is permanent.
    {.id = 1,
     .name = "order0",
     .summary = "order-0 bitwise model",
     .encode = &codec::encode_bitwise<model::Order0>,
     .decode = &codec::decode_bitwise<model::Order0>},
    // Codec 2: orders 1 to 6, mixed. Frozen at v0.2: its output is permanent.
    {.id = 2,
     .name = kMix6Name,
     .summary = "orders 1-6, logistic mixing",
     .encode = &levelled_encode<model::Mix6, kMix6Name>,
     .decode = &levelled_decode<model::Mix6, kMix6Name>},
#endif
    // Codec 3: orders 1 to 6, words and a match model, mixed and refined.
    // Frozen at v0.3: its output is permanent.
    {.id = 3,
     .name = kMix9Name,
     .summary = "bit histories, match model, word contexts, APM",
     .encode = &levelled_encode<model::Mix9, kMix9Name>,
     .decode = &levelled_decode<model::Mix9, kMix9Name>},
#ifndef CPRESS_TEXT_ONLY
    // Codec 4: ITCH 5.0 messages against an order table. Frozen at v0.5:
    // its output is permanent.
    {.id = 4,
     .name = kItchName,
     .summary = "ITCH 5.0 messages, field by field against an order table",
     .encode = &itch_encode,
     .decode = &itch_decode,
     .encode_stream = &itch_encode_stream,
     .decode_stream = &itch_decode_stream},
#endif
    // Codec 5: a dictionary of the input's words, then Mix10. Frozen at
    // v1.1: its output is permanent.
    {.id = 5,
     .name = kWordsName,
     .summary = "a dictionary of the input's words, then mix9 with order 7",
     .encode = &words_encode<model::Mix10, kWordsName>,
     .decode = &words_decode<model::Mix10, kWordsName>,
     .encode_stream = &words_encode_stream<model::Mix10, kWordsName>,
     .decode_stream = &words_decode_stream<model::Mix10, kWordsName>},
    // Codec 6: codec 5 with shortcuts. Frozen at v1.2: its output is
    // permanent.
    {.id = 6,
     .name = kWordsFlagName,
     .summary = "words, with a predicted-byte flag and skipped work",
     .encode = &words_encode<model::Mix10Flag, kWordsFlagName>,
     .decode = &words_decode<model::Mix10Flag, kWordsFlagName>,
     .encode_stream = &words_encode_stream<model::Mix10Flag, kWordsFlagName>,
     .decode_stream = &words_decode_stream<model::Mix10Flag, kWordsFlagName>},
    // Codec 7: codec 6 with byte classes, per-bit mixer weights and no
    // order 6. Frozen at v1.3: its output is permanent.
    {.id = 7,
     .name = kWordsClassName,
     .summary = "words2, with byte classes and mixer weights chosen per bit",
     .encode = &words_encode<model::Mix11, kWordsClassName>,
     .decode = &words_decode<model::Mix11, kWordsClassName>,
     .encode_stream = &words_encode_stream<model::Mix11, kWordsClassName>,
     .decode_stream = &words_decode_stream<model::Mix11, kWordsClassName>},
    // Codec 8: codec 7 with order 6 and a second layer of mixing. Frozen
    // at v1.4: its output is permanent.
    {.id = 8,
     .name = kWordsLayerName,
     .summary = "words3, with order 6 and a second layer of mixers and an APM",
     .encode = &words_encode<model::Mix12, kWordsLayerName>,
     .decode = &words_decode<model::Mix12, kWordsLayerName>,
     .encode_stream = &words_encode_stream<model::Mix12, kWordsLayerName>,
     .decode_stream = &words_decode_stream<model::Mix12, kWordsLayerName>},
    // Codec 9: codec 8 with run tables, in a quarter of the memory. Frozen
    // at v1.5: its output is permanent.
    {.id = 9,
     .name = kWordsRunName,
     .summary = "words4, with run entries in its tables, in a quarter of the memory",
     .encode = &words_encode<model::Mix13, kWordsRunName>,
     .decode = &words_decode<model::Mix13, kWordsRunName>,
     .encode_stream = &words_encode_stream<model::Mix13, kWordsRunName>,
     .decode_stream = &words_decode_stream<model::Mix13, kWordsRunName>},
});

// The default is one of them.
static_assert(std::ranges::any_of(kCodecs,
                                  [](const Codec& codec) { return codec.id == kDefaultCodecId; }));

}  // namespace

#ifndef CPRESS_TEXT_ONLY
namespace itch {

std::uint64_t evictions_recorded() noexcept {
    return g_evictions_recorded.load();
}

}  // namespace itch
#endif

std::span<const Codec> codecs() noexcept {
    return kCodecs;
}

const Codec* find_codec(std::uint8_t id) noexcept {
    for (const Codec& codec : kCodecs) {
        if (codec.id == id) return &codec;
    }
    return nullptr;
}

const Codec* find_codec(std::string_view name) noexcept {
    for (const Codec& codec : kCodecs) {
        if (codec.name == name) return &codec;
    }
    return nullptr;
}

const Codec& default_codec() noexcept {
    return *find_codec(kDefaultCodecId);
}

}  // namespace cpress
