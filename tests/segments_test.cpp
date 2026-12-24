// Codec 10's framing: every mix of text, code and other binary comes back,
// each stretch in a segment of its kind; the archive does not depend on the
// platform; and a stream that breaks a rule of the format is refused by the
// check for that rule.
#include "check.hpp"
#include "words6_at_level.hpp"

#include "codec/bitwise.hpp"
#include "codec/buffer_stream.hpp"
#include "codec/levelled.hpp"
#include "codec/segments.hpp"
#include "cpress/cpress.hpp"
#include "model/words6_model.hpp"
#include "text/word_transform.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace cpress::test {
namespace {

using codec::kProfileBlockBytes;
using codec::Profile;
using codec::Segment;
using model::Contents;
using model::Words6Model;

void append(cpress::Bytes& to, const cpress::Bytes& bytes) {
    to.insert(to.end(), bytes.begin(), bytes.end());
}

// Two blocks of text, one of code, one of records, a block of text again
// and code that ends inside a block.
cpress::Bytes mixed_input() {
    cpress::Bytes input = sample_text(2 * kProfileBlockBytes);
    append(input, sample_code(kProfileBlockBytes));
    append(input, sample_records(kProfileBlockBytes, 28));
    append(input, sample_text(kProfileBlockBytes));
    append(input, sample_code(10'001));
    return input;
}

void test_blocks_become_segments() {
    const cpress::Bytes input = mixed_input();
    codec::SpanSource source(input);
    codec::detail::TextBlocks text_blocks(source);
    cpress::Bytes text(input.size());
    text.resize(codec::read_fully(text_blocks, text));
    cpress::Bytes expected_text = sample_text(2 * kProfileBlockBytes);
    append(expected_text, sample_text(kProfileBlockBytes));
    CHECK(text == expected_text);

    struct Expected {
        Profile profile;
        std::uint64_t size;
        bool has_dictionary;
    };
    constexpr std::array<Expected, 5> kExpected{{{Profile::Text, 2 * kProfileBlockBytes, true},
                                                 {Profile::X86, kProfileBlockBytes, false},
                                                 {Profile::Binary, kProfileBlockBytes, false},
                                                 {Profile::Text, kProfileBlockBytes, false},
                                                 {Profile::X86, 10'001, false}}};
    const std::vector<Segment>& segments = text_blocks.segments();
    CHECK(segments.size() == kExpected.size());
    if (segments.size() != kExpected.size()) return;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        CHECK(segments[i].profile == kExpected.at(i).profile);
        CHECK(segments[i].size == kExpected.at(i).size);
        CHECK(segments[i].has_dictionary == kExpected.at(i).has_dictionary);
    }
}

// The registry's codec, whole. The checksum is of the archive, as in
// roundtrip.cpp: no other input there has segments of every kind.
void test_mixed_input_comes_back() {
    constexpr std::uint32_t kArchiveCrc32 = 0xaefa879c;
    const cpress::Codec* codec = cpress::find_codec(std::string_view{"words6"});
    CHECK(codec != nullptr);
    if (codec == nullptr) return;
    const cpress::Bytes input = mixed_input();
    const cpress::Bytes archive = cpress::compress(input, *codec);
    CHECK(cpress::decompress(archive) == input);
    CHECK(archive.size() < input.size() / 4);
    const std::uint32_t crc32 = cpress::crc32(archive);
    CHECK(crc32 == kArchiveCrc32);
    if (crc32 != kArchiveCrc32) {
        std::cerr << "  the mixed archive's CRC-32 is 0x" << std::hex << crc32 << std::dec << "\n";
    }
}

// The most a segment's numbers can be survives being written and read, and
// takes no more bytes than a reader allows.
void test_numbers() {
    constexpr std::uint64_t kMost = (std::uint64_t{1} << 63) - 1;
    for (const std::uint64_t number :
         {std::uint64_t{0}, std::uint64_t{127}, std::uint64_t{128}, std::uint64_t{300}, kMost}) {
        cpress::Bytes bytes;
        codec::detail::append_number(number, bytes);
        codec::SpanSource source(bytes);
        CHECK(codec::detail::read_number(source) == number);
        CHECK(bytes.size() <= codec::detail::kMostNumberBytes);
    }
}

// ---- Streams no encoder writes ----

// Bytes of a stream, coded as `contents`: a segment's head, which the model
// codes as what came before it, or a segment's content.
struct Piece {
    Contents contents;
    cpress::Bytes bytes;
};

// A segment's head: 4 * blocks + profile, below 128.
cpress::Bytes head(std::uint8_t blocks, std::uint8_t profile) {
    return {static_cast<std::uint8_t>((4 * blocks) + profile)};
}

constexpr std::uint8_t kText = 0;
constexpr std::uint8_t kBinary = 1;

// The payload of codec 10 whose stream is `pieces`, stating `stream_size`.
cpress::Bytes payload_of(const std::vector<Piece>& pieces, std::uint64_t stream_size) {
    cpress::Bytes payload;
    codec::VectorSink sink(payload);
    codec::write_stream_head({.level = Words6Model::kMinLevel, .stream_size = stream_size}, sink);
    Words6Model predictor(Words6Model::kMinLevel);
    codec::BitwiseSink coded(predictor, sink);
    for (const Piece& piece : pieces) {
        coded.catch_up();
        predictor.switch_to(piece.contents);
        coded.write(piece.bytes);
    }
    coded.finish();
    return payload;
}

// What decoding `pieces` as `original_size` bytes says: the Error's text, or
// "" if it is accepted.
std::string error_of(const std::vector<Piece>& pieces, std::uint64_t original_size) {
    std::uint64_t stream_size = 0;
    for (const Piece& piece : pieces) stream_size += piece.bytes.size();
    const cpress::Codec* codec = cpress::find_codec(std::string_view{"words6"});
    try {
        cpress::Bytes output;
        codec->decode(payload_of(pieces, stream_size), original_size, output);
    } catch (const cpress::Error& e) {
        return e.what();
    }
    return {};
}

bool refused(const std::vector<Piece>& pieces, std::uint64_t original_size, std::string_view why) {
    return error_of(pieces, original_size).find(why) != std::string::npos;
}

// Each stream breaks one rule. The first two break none.
void test_malformed_streams_are_refused() {
    const cpress::Bytes ten(10, 'x');
    const cpress::Bytes text = text::forward(ten);
    const auto text_size = static_cast<std::uint8_t>(text.size());
    CHECK(error_of({{Contents::Text, head(1, kBinary)}, {Contents::Binary, ten}}, 10).empty());
    CHECK(error_of({{Contents::Text, {4, text_size}}, {Contents::Text, text}}, 10).empty());

    CHECK(refused({}, 10, "cut short"));
    CHECK(refused({{Contents::Text, {0x81}}}, 10, "cut short"));
    CHECK(refused({{Contents::Text, cpress::Bytes(10, 0x80)}}, 10, "too long"));
    CHECK(refused({{Contents::Text, head(1, 3)}, {Contents::Binary, ten}}, 10, "no known"));
    CHECK(refused({{Contents::Text, head(0, kBinary)}, {Contents::Binary, ten}}, 10, "empty"));
    CHECK(refused({{Contents::Text, head(2, kBinary)}, {Contents::Binary, ten}}, 10, "goes past"));

    // A segment that needs more bytes than the stream has left.
    CHECK(refused({{Contents::Text, head(1, kBinary)}, {Contents::Binary, ten}}, 11, "goes past"));
    CHECK(refused(
        {{Contents::Text, {4, static_cast<std::uint8_t>(text_size + 1)}}, {Contents::Text, text}},
        10, "goes past"));
    // Text that stops short, and a stream that goes on.
    CHECK(refused({{Contents::Text, {4, text_size}}, {Contents::Text, text}}, 11, "less than"));
    CHECK(refused({{Contents::Text, head(1, kBinary)}, {Contents::Binary, ten}}, 9, "left over"));
    CHECK(refused({{Contents::Text, head(1, kText)}}, 0, "left over"));
}

// A stream longer than any input of the size gives is refused before
// anything is decoded, so a dictionary of no use cannot cost a decoder time.
void test_stream_size_limit() {
    const cpress::Codec* codec = cpress::find_codec(std::string_view{"words6"});
    const auto refuses = [&](std::uint64_t original_size, std::uint64_t stream_size) {
        cpress::Bytes output;
        try {
            codec->decode(payload_of({}, stream_size), original_size, output);
        } catch (const cpress::Error& e) {
            return std::string_view(e.what()).find("larger than any") != std::string_view::npos;
        }
        return false;
    };
    for (const std::uint64_t size :
         {std::uint64_t{0}, std::uint64_t{1}, std::uint64_t{1'000'000}}) {
        const std::uint64_t most = codec::detail::most_stream_bytes(size);
        CHECK(!refuses(size, most));
        CHECK(refuses(size, most + 1));
    }
    CHECK(codec::detail::most_stream_bytes(~std::uint64_t{0}) == ~std::uint64_t{0});
}

// The first text segment brings the dictionary the later ones use, so text
// that changes between segments still shares its words.
void test_text_segments_share_a_dictionary() {
    const cpress::Bytes text = sample_text(20'000);
    const cpress::ByteView first = cpress::ByteView(text).first(9'000);
    const cpress::ByteView second = cpress::ByteView(text).subspan(9'000);
    codec::SpanSource whole(text);
    const text::Dictionary dictionary(whole);

    cpress::Bytes first_stream;
    cpress::Bytes second_stream;
    codec::SpanSource first_source(first);
    codec::SpanSource second_source(second);
    codec::VectorSink first_sink(first_stream);
    codec::VectorSink second_sink(second_stream);
    CHECK(dictionary.forward(first_source, first_sink) == first.size());
    CHECK(dictionary.forward_text(second_source, second_sink) == second.size());
    CHECK(second_stream.size() < second.size());

    text::Inverse words;
    cpress::Bytes output;
    codec::VectorSink output_sink(output);
    codec::SpanSource first_coded(first_stream);
    codec::SpanSource second_coded(second_stream);
    words.expand(first_coded, first.size(), output_sink);
    words.expand(second_coded, second.size(), output_sink);
    CHECK(output == text);
}

void test_part_of_a_source() {
    const cpress::Bytes data = random_bytes(100, 0xDA27);
    codec::SpanSource whole(data);
    cpress::Bytes buffer(200);
    codec::PartSource first(whole, 30);
    CHECK(codec::read_fully(first, buffer) == 30);
    codec::PartSource rest(whole, 1'000);
    CHECK(codec::read_fully(rest, buffer) == 70);
    CHECK(buffer.at(0) == data.at(30));
}

// Levels no input is given by size, from the smallest to the largest.
void test_every_level_decodes() {
    const cpress::Bytes data = sample_text(1'000);
    const cpress::Codec* codec = cpress::find_codec(std::string_view{"words6"});
    for (const cpress::Codec& at_level :
         {words6_at_level<Words6Model::kMinLevel>(), words6_at_level<Words6Model::kMaxLevel>()}) {
        cpress::Bytes payload;
        at_level.encode(data, payload);
        cpress::Bytes decoded;
        CHECK(!throws_error([&] { codec->decode(payload, data.size(), decoded); }));
        CHECK(decoded == data);
    }
}

}  // namespace

void run_segments_tests() {
    test_blocks_become_segments();
    test_mixed_input_comes_back();
    test_numbers();
    test_malformed_streams_are_refused();
    test_stream_size_limit();
    test_text_segments_share_a_dictionary();
    test_part_of_a_source();
    test_every_level_decodes();
}

}  // namespace cpress::test
