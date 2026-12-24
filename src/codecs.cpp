// The codec registry: every codec cpress knows, by id and name, and the
// functions that run each one on whole buffers or as a stream. The framing
// is each family's own: codec/levelled.hpp and itch/itch_codec.hpp.
#include "codec/bitwise.hpp"
#include "codec/levelled.hpp"
#include "codec/segments.hpp"
#include "cpress/cpress.hpp"
#include "model/words6_model.hpp"

// CPRESS_LTCB_BUILD builds codecs 0 and 10 only: the decompressor for the
// Large Text Compression Benchmark, which counts its zipped source.
#ifndef CPRESS_LTCB_BUILD
#include "itch/itch_codec.hpp"
#include "model/frozen/context_mix.hpp"
#include "model/frozen/mix6.hpp"
#include "model/frozen/order0.hpp"
#include "model/words5_model.hpp"
#endif

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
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

// The codecs' names, which their error messages give too.
#ifndef CPRESS_LTCB_BUILD
constexpr std::string_view kMix6Name = "mix6";
constexpr std::string_view kMix9Name = "mix9";
constexpr std::string_view kWordsName = "words";
constexpr std::string_view kWordsFlagName = "words2";
constexpr std::string_view kWordsClassName = "words3";
constexpr std::string_view kWordsLayerName = "words4";
constexpr std::string_view kWordsRunName = "words5";
#endif
constexpr std::string_view kSegmentsName = "words6";

// The codec used when none is named: in the benchmark's build, the one it
// has. words5 beats mix9 by 13% on enwik9 in
// at most 1,460 MiB, at about twice the time; below about 1 MB of text mix9
// is smaller, but by few bytes.
#ifndef CPRESS_LTCB_BUILD
constexpr std::uint8_t kDefaultCodecId = 9;
#else
constexpr std::uint8_t kDefaultCodecId = 10;
#endif

// New codecs are added here. Ids are part of the file format: never reuse
// or renumber one once an archive using it could exist.
constexpr auto kCodecs = std::to_array<Codec>({
    {.id = 0,
     .name = "stored",
     .summary = "no compression (stage 0 placeholder)",
     .encode = &stored_encode,
     .decode = &stored_decode},
#ifndef CPRESS_LTCB_BUILD
    // Codec 1: order-0 bitwise model. Frozen at v0.1: its output is permanent.
    {.id = 1,
     .name = "order0",
     .summary = "order-0 bitwise model",
     .encode = &codec::encode_bitwise<model::frozen::Order0>,
     .decode = &codec::decode_bitwise<model::frozen::Order0>},
    // Codec 2: orders 1 to 6, mixed. Frozen at v0.2: its output is permanent.
    {.id = 2,
     .name = kMix6Name,
     .summary = "orders 1-6, logistic mixing",
     .encode = &codec::levelled_encode<model::frozen::Mix6, kMix6Name>,
     .decode = &codec::levelled_decode<model::frozen::Mix6, kMix6Name>},
    // Codec 3: orders 1 to 6, words and a match model, mixed and refined.
    // Frozen at v0.3: its output is permanent.
    {.id = 3,
     .name = kMix9Name,
     .summary = "bit histories, match model, word contexts, APM",
     .encode = &codec::levelled_encode<model::frozen::Mix9Model, kMix9Name>,
     .decode = &codec::levelled_decode<model::frozen::Mix9Model, kMix9Name>},
    // Codec 4: ITCH 5.0 messages against an order table. Frozen at v0.5:
    // its output is permanent.
    {.id = 4,
     .name = itch::kCodecName,
     .summary = "ITCH 5.0 messages, field by field against an order table",
     .encode = &itch::encode,
     .decode = &itch::decode,
     .encode_stream = &itch::encode_stream,
     .decode_stream = &itch::decode_stream},
    // Codec 5: a dictionary of the input's words, then mix9's model with
    // order 7. Frozen at v1.1: its output is permanent.
    {.id = 5,
     .name = kWordsName,
     .summary = "a dictionary of the input's words, then mix9 with order 7",
     .encode = &codec::words_encode<model::frozen::WordsModel, kWordsName>,
     .decode = &codec::words_decode<model::frozen::WordsModel, kWordsName>,
     .encode_stream = &codec::words_encode_stream<model::frozen::WordsModel, kWordsName>,
     .decode_stream = &codec::words_decode_stream<model::frozen::WordsModel, kWordsName>},
    // Codec 6: codec 5 with shortcuts. Frozen at v1.2: its output is
    // permanent.
    {.id = 6,
     .name = kWordsFlagName,
     .summary = "words, with a predicted-byte flag and skipped work",
     .encode = &codec::words_encode<model::frozen::Words2Model, kWordsFlagName>,
     .decode = &codec::words_decode<model::frozen::Words2Model, kWordsFlagName>,
     .encode_stream = &codec::words_encode_stream<model::frozen::Words2Model, kWordsFlagName>,
     .decode_stream = &codec::words_decode_stream<model::frozen::Words2Model, kWordsFlagName>},
    // Codec 7: codec 6 with byte classes, per-bit mixer weights and no
    // order 6. Frozen at v1.3: its output is permanent.
    {.id = 7,
     .name = kWordsClassName,
     .summary = "words2, with byte classes and mixer weights chosen per bit",
     .encode = &codec::words_encode<model::frozen::Words3Model, kWordsClassName>,
     .decode = &codec::words_decode<model::frozen::Words3Model, kWordsClassName>,
     .encode_stream = &codec::words_encode_stream<model::frozen::Words3Model, kWordsClassName>,
     .decode_stream = &codec::words_decode_stream<model::frozen::Words3Model, kWordsClassName>},
    // Codec 8: codec 7 with order 6 and a second layer of mixing. Frozen
    // at v1.4: its output is permanent.
    {.id = 8,
     .name = kWordsLayerName,
     .summary = "words3, with order 6 and a second layer of mixers and an APM",
     .encode = &codec::words_encode<model::frozen::Words4Model, kWordsLayerName>,
     .decode = &codec::words_decode<model::frozen::Words4Model, kWordsLayerName>,
     .encode_stream = &codec::words_encode_stream<model::frozen::Words4Model, kWordsLayerName>,
     .decode_stream = &codec::words_decode_stream<model::frozen::Words4Model, kWordsLayerName>},
    // Codec 9: codec 8 with run tables, in a quarter of the memory. Frozen
    // at v1.5: its output is permanent.
    {.id = 9,
     .name = kWordsRunName,
     .summary = "words4, with run entries in its tables, in a quarter of the memory",
     .encode = &codec::words_encode<model::Words5Model, kWordsRunName>,
     .decode = &codec::words_decode<model::Words5Model, kWordsRunName>,
     .encode_stream = &codec::words_encode_stream<model::Words5Model, kWordsRunName>,
     .decode_stream = &codec::words_decode_stream<model::Words5Model, kWordsRunName>},
#endif
    // Codec 10: codec 9 for any data, with a profile for each part of the
    // input. Not frozen: its output may still change (docs/stages/stage-13.md).
    {.id = 10,
     .name = kSegmentsName,
     .summary = "words5 for any data: text, x86 code and other binary each its own way",
     .encode = &codec::segments_encode<model::Words6Model, kSegmentsName>,
     .decode = &codec::segments_decode<model::Words6Model, kSegmentsName>,
     .encode_stream = &codec::segments_encode_stream<model::Words6Model, kSegmentsName>,
     .decode_stream = &codec::segments_decode_stream<model::Words6Model, kSegmentsName>},
});

// The default is one of them.
static_assert(std::ranges::any_of(kCodecs,
                                  [](const Codec& codec) { return codec.id == kDefaultCodecId; }));

}  // namespace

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
