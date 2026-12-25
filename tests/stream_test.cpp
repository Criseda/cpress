// Streaming: file to file makes the same archive and the same data as
// buffer to buffer, for every codec; block edges are not special; an input
// that changes between reads is refused; and a bad archive leaves nothing
// behind.
#include "check.hpp"
#include "itch_sample.hpp"
#include "scratch_directory.hpp"

#include "codec/bitwise.hpp"
#include "codec/block_profile.hpp"
#include "codec/buffer_stream.hpp"
#include "codec/messages.hpp"
#include "cpress/cpress.hpp"
#include "cpress/io.hpp"
#include "cpress/stream.hpp"
#include "flush_file.hpp"
#include "itch/message_model.hpp"
#include "itch/schema.hpp"
#include "model/frozen/context_mix.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <limits>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cpress::test {
namespace {

namespace fs = std::filesystem;

// The archive compress_file() makes of `data` and what decompress_file()
// makes of that, both through files.
struct ThroughFiles {
    cpress::Bytes archive;
    cpress::Bytes restored;
};

ThroughFiles through_files(const ScratchDirectory& scratch, const cpress::Bytes& data,
                           const cpress::Codec& codec) {
    const fs::path input = scratch.file("input");
    const fs::path archive = scratch.file("archive.cpz");
    const fs::path output = scratch.file("output");
    cpress::write_file(input, data);
    cpress::compress_file(input, archive, codec);
    cpress::decompress_file(archive, output);
    return {.archive = cpress::read_file(archive), .restored = cpress::read_file(output)};
}

// The two ways in and the three ways out agree, for every codec: those that
// stream and those that are run on whole buffers behind the same functions.
void test_files_and_buffers_agree() {
    const ScratchDirectory scratch;
    const std::vector<cpress::Bytes> inputs{
        {},
        {0x42},
        sample_text(3'000),
        random_bytes(5'000, 0x57E4),
        itch_sample({.messages = 2'000, .seed = 0xF11E}),
    };
    for (const cpress::Codec& codec : cpress::codecs()) {
        for (const cpress::Bytes& data : inputs) {
            try {
                const cpress::Bytes archive = cpress::compress(data, codec);
                const ThroughFiles files = through_files(scratch, data, codec);
                CHECK(files.archive == archive);
                CHECK(files.restored == data);
                CHECK(cpress::decompress(archive) == data);

                cpress::Bytes streamed;
                codec::VectorSink sink(streamed);
                cpress::decompress(archive, sink);
                CHECK(streamed == data);
            } catch (const std::exception& e) {
                ++g_failures;
                std::cerr << "codec '" << codec.name << "' through files threw: " << e.what()
                          << "\n";
            }
        }
    }
    // Only the three files of the last round are left: no temporary one.
    CHECK(scratch.names() == (std::vector<std::string>{"archive.cpz", "input", "output"}));
}

// A sink that keeps what it is given and how it came.
class RecordingSink final : public ByteSink {
public:
    void write(cpress::ByteView bytes) override {
        all.insert(all.end(), bytes.begin(), bytes.end());
        largest = std::max(largest, bytes.size());
        ++writes;
    }
    cpress::Bytes all;
    std::size_t largest = 0;
    std::size_t writes = 0;
};

// A source that gives a few bytes at a time, never a full buffer.
class TrickleSource final : public ByteSource {
public:
    explicit TrickleSource(cpress::ByteView bytes) : left_(bytes) {}
    std::size_t read(std::span<std::uint8_t> buffer) override {
        const std::size_t count = std::min({buffer.size(), left_.size(), std::size_t{7}});
        std::ranges::copy(left_.first(count), buffer.begin());
        left_ = left_.subspan(count);
        return count;
    }

private:
    cpress::ByteView left_;
};

// An output with no memory left, as a vector is that cannot grow.
class ExhaustedSink final : public ByteSink {
public:
    void write(cpress::ByteView /*bytes*/) override {
        throw std::bad_alloc();
    }
};

// Running out of memory while decoding is an Error, for every codec: the
// archive decides how much its output needs, so a caller who catches Error
// must not be ended by a std::bad_alloc.
void test_out_of_memory_is_an_error() {
    const cpress::Bytes data = sample_text(3'000);
    for (const cpress::Codec& codec : cpress::codecs()) {
        const cpress::Bytes archive = cpress::compress(data, codec);
        ExhaustedSink sink;
        CHECK(throws_error([&] { cpress::decompress(archive, sink); }));
    }
}

// So is an archive said to be larger than any vector can be: codecs that
// cannot stream read it whole, which must not end in a std::length_error.
void test_impossible_archive_size_is_an_error() {
    const cpress::Bytes data = sample_text(3'000);
    for (const cpress::Codec& codec : cpress::codecs()) {
        const cpress::Bytes archive = cpress::compress(data, codec);
        codec::SpanSource source(archive);
        cpress::Bytes output;
        codec::VectorSink sink(output);
        CHECK(throws_error(
            [&] { cpress::decompress(source, std::numeric_limits<std::size_t>::max(), sink); }));
    }
}

// Block edges are nowhere in what the driver writes: with the smallest
// blocks and short reads, the payload equals the one-block payload and
// decodes at every block size.
void test_block_edges_change_nothing() {
    constexpr int kLevel = itch::MessageModel::kMinLevel;
    cpress::Bytes stream = itch_sample({.messages = 1'500, .seed = 0xED6E});
    stream.resize(stream.size() - 5);                              // half a message at the end
    stream.insert(stream.begin() + 4'000, {0, 1, 2, 3, 4, 5, 6});  // and bytes that are not one

    cpress::Bytes one_block;
    {
        itch::MessageModel model(kLevel);
        codec::SpanSource source(stream);
        codec::VectorSink sink(one_block);
        CHECK(codec::encode_messages(model, source, sink) == stream.size());
    }

    for (const std::size_t block :
         {itch::kMaxFramedBytes, itch::kMaxFramedBytes + 1, std::size_t{100}, std::size_t{4'096},
          stream.size() - 1, stream.size(), stream.size() + 1}) {
        RecordingSink coded;
        {
            itch::MessageModel model(kLevel);
            TrickleSource source(stream);
            CHECK(codec::encode_messages(model, source, coded, block) == stream.size());
        }
        CHECK(coded.all == one_block);

        RecordingSink decoded;
        itch::MessageModel model(kLevel);
        TrickleSource payload(coded.all);
        codec::decode_messages(model, payload, coded.all.size(), stream.size(), decoded, block);
        CHECK(decoded.all == stream);
        // Handed over a block at a time: never much more than a block.
        CHECK(decoded.largest < block + itch::kMaxFramedBytes);
        // More than one write, unless one block holds everything.
        if (block < stream.size()) CHECK(decoded.writes > 1);
    }
}

// And at the real block size, through files: an input of one block and one
// byte, so that the last read finds a single byte.
void test_more_than_a_block_through_files() {
    const cpress::Codec* codec = cpress::find_codec(std::string_view{"itch"});
    CHECK(codec != nullptr);
    if (codec == nullptr) return;
    CHECK(codec->encode_stream != nullptr);
    CHECK(codec->decode_stream != nullptr);

    cpress::Bytes data = itch_sample({.messages = 40'000, .seed = 0xB10C});
    CHECK(data.size() > codec::kBlockBytes + 1);
    data.resize(codec::kBlockBytes + 1);

    const ScratchDirectory scratch;
    const ThroughFiles files = through_files(scratch, data, *codec);
    CHECK(files.restored == data);
    CHECK(files.archive == cpress::compress(data, *codec));
}

// True if decompress_file() throws cpress::Error for `archive` and leaves
// the directory holding the archive alone.
bool rejected_leaving_nothing(const ScratchDirectory& scratch, const cpress::Bytes& archive) {
    const fs::path path = scratch.file("bad.cpz");
    cpress::write_file(path, archive);
    const bool threw = throws_error([&] { cpress::decompress_file(path, scratch.file("output")); });
    return threw && scratch.names() == std::vector<std::string>{"bad.cpz"};
}

// A bad archive leaves no output and no temporary file, whichever check
// catches it: the codec's own, the size, or the checksum, which only fails
// once everything has been written.
void test_bad_archive_leaves_nothing() {
    const ScratchDirectory scratch;
    const cpress::Bytes data = itch_sample({.messages = 3'000, .seed = 0xBAD});
    for (const cpress::Codec& codec : cpress::codecs()) {
        const cpress::Bytes good = cpress::compress(data, codec);

        cpress::Bytes corrupt = good;
        corrupt.at(good.size() / 2) ^= 0x40;
        CHECK(rejected_leaving_nothing(scratch, corrupt));

        cpress::Bytes truncated = good;
        truncated.resize(good.size() - 7);
        CHECK(rejected_leaving_nothing(scratch, truncated));

        cpress::Bytes wrong_checksum = good;
        wrong_checksum.at(cpress::kHeaderSize - 1) ^= 0x01;
        CHECK(rejected_leaving_nothing(scratch, wrong_checksum));

        CHECK(rejected_leaving_nothing(scratch, {}));
    }

    // And compress_file() leaves no archive when it cannot read its input.
    CHECK(throws_error(
        [&] { cpress::compress_file(scratch.file("no-such-input"), scratch.file("never.cpz")); }));
    CHECK(scratch.names() == std::vector<std::string>{"bad.cpz"});

    // An output that was there before a failed decompression is still there.
    const fs::path kept = scratch.file("output");
    cpress::write_file(kept, cpress::Bytes{1, 2, 3});
    CHECK(throws_error([&] { cpress::decompress_file(scratch.file("bad.cpz"), kept); }));
    CHECK(cpress::read_file(kept) == (cpress::Bytes{1, 2, 3}));
}

// Files that already have the temporary names are left as they were, and
// nothing else is left behind. Beside the archive, a file has the first name
// and a directory with a file in it the second; beside the output, a file
// has the first.
void test_taken_temporary_names_are_untouched() {
    const ScratchDirectory scratch;
    const cpress::Bytes data = sample_text(2'000);
    const cpress::Bytes theirs{7, 7, 7};
    const fs::path taken_directory = scratch.file("input.cpz.cpress-tmp1");
    cpress::write_file(scratch.file("input"), data);
    cpress::write_file(scratch.file("input.cpz.cpress-tmp"), theirs);
    fs::create_directory(taken_directory);
    cpress::write_file(taken_directory / "partial", theirs);
    cpress::write_file(scratch.file("output.cpress-tmp"), theirs);

    cpress::compress_file(scratch.file("input"), scratch.file("input.cpz"));
    cpress::decompress_file(scratch.file("input.cpz"), scratch.file("output"));

    CHECK(cpress::read_file(scratch.file("output")) == data);
    CHECK(cpress::read_file(scratch.file("input.cpz.cpress-tmp")) == theirs);
    CHECK(cpress::read_file(taken_directory / "partial") == theirs);
    CHECK(cpress::read_file(scratch.file("output.cpress-tmp")) == theirs);
    CHECK(scratch.names() ==
          (std::vector<std::string>{"input", "input.cpz", "input.cpz.cpress-tmp",
                                    "input.cpz.cpress-tmp1", "output", "output.cpress-tmp"}));
}

// Codec 0, but with a stream encoder that calls `Interrupt` once the run is
// under way: where a test makes something happen during it.
template <auto Interrupt>
constexpr cpress::Codec kInterrupted{
    .id = 0,
    .name = "interrupted",
    .summary = "stored, for tests",
    .encode = nullptr,
    .decode = nullptr,
    .encode_stream =
        [](ByteSource& input, std::uint64_t size, ByteSink& output) {
            cpress::Bytes data(static_cast<std::size_t>(size));
            CHECK(codec::read_fully(input, data) == data.size());
            Interrupt();
            output.write(data);
        },
};

// A file that is at the output's name when the output is complete, though
// not when the run began, is replaced only if the caller says so.
void test_replaces_only_if_told() {
    static const ScratchDirectory scratch;
    static const fs::path input = scratch.file("input");
    static const fs::path archive = scratch.file("archive.cpz");
    static const cpress::Bytes theirs{7, 7, 7};
    const cpress::Bytes data = sample_text(2'000);
    cpress::write_file(input, data);
    constexpr const cpress::Codec& kAppears =
        kInterrupted<[] { cpress::write_file(archive, theirs); }>;

    CHECK(
        throws_error([&] { cpress::compress_file(input, archive, kAppears, {.replace = false}); }));
    CHECK(cpress::read_file(archive) == theirs);
    cpress::compress_file(input, archive, kAppears, {.replace = true});
    CHECK(cpress::decompress(cpress::read_file(archive)) == data);

    const fs::path output = scratch.file("output");
    cpress::decompress_file(archive, output, {.replace = false});
    CHECK(cpress::read_file(output) == data);
    CHECK(fs::hard_link_count(output) == 1);  // the temporary name is gone
    cpress::write_file(output, theirs);
    CHECK(throws_error([&] { cpress::decompress_file(archive, output, {.replace = false}); }));
    CHECK(cpress::read_file(output) == theirs);
    cpress::decompress_file(archive, output, {.replace = true});
    CHECK(cpress::read_file(output) == data);

    CHECK(scratch.names() == (std::vector<std::string>{"archive.cpz", "input", "output"}));
}

// A flush is a precaution: a file that cannot be opened again, here because
// it is not there, is no error.
void test_flush_that_cannot_open_is_no_error() {
    const ScratchDirectory scratch;
    const fs::path file = scratch.file("file");
    CHECK(!throws_error([&] { cpress::detail::flush_to_disk(file); }));
    CHECK(scratch.names().empty());
    cpress::write_file(file, cpress::Bytes{1, 2, 3});
    CHECK(!throws_error([&] { cpress::detail::flush_to_disk(file); }));
    CHECK(cpress::read_file(file) == (cpress::Bytes{1, 2, 3}));
}

// A run whose stop flag is set, before it or part way, throws and leaves
// nothing, whether its codec streams or not.
void test_stopped_run_leaves_nothing() {
    static std::atomic<bool> stop{false};
    const ScratchDirectory scratch;
    const fs::path input = scratch.file("input");
    const fs::path archive = scratch.file("archive.cpz");
    const fs::path output = scratch.file("output");
    cpress::write_file(input, sample_text(2'000));
    CHECK(throws_error([&] {
        cpress::compress_file(input, archive, kInterrupted<[] { stop = true; }>, {.stop = &stop});
    }));
    CHECK(scratch.names() == std::vector<std::string>{"input"});

    for (const cpress::Codec& codec : cpress::codecs()) {
        stop = false;
        cpress::compress_file(input, archive, codec, {.stop = &stop});
        stop = true;
        CHECK(throws_error([&] { cpress::decompress_file(archive, output, {.stop = &stop}); }));
        CHECK(scratch.names() == (std::vector<std::string>{"archive.cpz", "input"}));
        fs::remove(archive);
        CHECK(throws_error([&] { cpress::compress_file(input, archive, codec, {.stop = &stop}); }));
        CHECK(scratch.names() == std::vector<std::string>{"input"});
    }
}

// The checksum of data that arrives in pieces is the checksum of the whole.
void test_crc32_in_pieces() {
    const cpress::Bytes data = random_bytes(10'000, 0xC2C);
    const cpress::ByteView whole(data);
    const std::uint32_t expected = cpress::crc32(whole);
    for (const std::size_t cut :
         {std::size_t{0}, std::size_t{1}, std::size_t{4'096}, data.size()}) {
        CHECK(cpress::crc32(whole.subspan(cut), cpress::crc32(whole.first(cut))) == expected);
    }
    std::uint32_t crc = 0;
    for (const std::uint8_t& byte : data) crc = cpress::crc32({&byte, 1}, crc);
    CHECK(crc == expected);
}

// The same for the bitwise driver: blocks of a few bytes, one empty, give
// the payload coded whole, and it decodes read back in small short blocks.
// Mix10Flag flags and prefetches, pairing each byte with the next across
// an edge.
void test_bitwise_block_edges_change_nothing() {
    using Model = model::frozen::Words2Model;
    const cpress::Bytes data = sample_text(3'000);
    cpress::Bytes whole;
    {
        Model predictor(Model::kMinLevel);
        codec::encode_bitwise(predictor, data, whole);
    }
    for (const std::size_t block :
         {std::size_t{1}, std::size_t{2}, std::size_t{7}, std::size_t{500}}) {
        cpress::Bytes payload;
        {
            Model predictor(Model::kMinLevel);
            codec::BitwiseEncoder encoder(predictor, payload);
            encoder.encode({});
            for (std::size_t at = 0; at < data.size(); at += block) {
                encoder.encode(
                    cpress::ByteView(data).subspan(at, std::min(block, data.size() - at)));
            }
            encoder.finish();
        }
        CHECK(payload == whole);

        Model predictor(Model::kMinLevel);
        TrickleSource source(whole);
        codec::BitwiseDecoder decoder(predictor, source, whole.size(), data.size(), block);
        cpress::Bytes decoded(data.size());
        for (std::size_t at = 0; at < decoded.size(); at += block) {
            const std::size_t count = std::min(block, decoded.size() - at);
            CHECK(decoder.read(std::span(decoded).subspan(at, count)) == count);
        }
        std::array<std::uint8_t, 1> spare{};
        CHECK(decoder.read(spare) == 0);
        CHECK(!throws_error([&] { decoder.finish(); }));
        CHECK(decoded == data);
    }
}

// A source that gives one buffer on its first read and another after each
// rewind: a file that changes between reads.
class ChangingSource final : public ByteSource {
public:
    explicit ChangingSource(std::vector<cpress::Bytes> reads)
        : reads_(std::move(reads)), left_(reads_.front()) {}

    std::size_t read(std::span<std::uint8_t> buffer) override {
        const std::size_t count = std::min(buffer.size(), left_.size());
        std::ranges::copy(left_.first(count), buffer.begin());
        left_ = left_.subspan(count);
        return count;
    }

    void rewind() override {
        ++read_;
        CHECK(read_ < reads_.size());
        left_ = reads_.at(read_);
    }

private:
    std::vector<cpress::Bytes> reads_;
    std::size_t read_ = 0;
    cpress::ByteView left_;
};

// The word codecs read their input three times: to choose the dictionary,
// to measure the stream, and to code it. Any dictionary codes any input, so
// a change after the first read makes a good archive of what the last read
// gave; a change after the second is refused, whether the input grew or
// only its stream did.
void test_changed_input_is_refused(std::string_view codec_name) {
    const cpress::Codec* codec = cpress::find_codec(codec_name);
    CHECK(codec != nullptr);
    if (codec == nullptr) return;
    const cpress::Bytes before = sample_text(3'000);
    cpress::Bytes mixed_case = before;  // "tHe" is no word, so its stream is longer
    const std::string_view the = "the ";
    const auto word = std::ranges::search(mixed_case, the);
    CHECK(!word.empty());
    word[1] = 'H';
    cpress::Bytes longer = before;
    longer.push_back('.');

    const auto encode = [&](std::vector<cpress::Bytes> reads, cpress::Bytes& payload) {
        ChangingSource source(std::move(reads));
        codec::VectorSink sink(payload);
        codec->encode_stream(source, before.size(), sink);
    };
    cpress::Bytes payload;
    CHECK(!throws_error([&] { encode({before, mixed_case, mixed_case}, payload); }));
    cpress::Bytes decoded;
    codec->decode(payload, mixed_case.size(), decoded);
    CHECK(decoded == mixed_case);

    cpress::Bytes refused;
    CHECK(throws_error([&] { encode({before, before, mixed_case}, refused); }));
    CHECK(throws_error([&] { encode({before, before, longer}, refused); }));
    CHECK(throws_error([&] { encode({before, longer, longer}, refused); }));
}

// Codec 10 writes each text segment's size ahead of it. A change that makes
// one segment's stream longer and another's as much shorter leaves the total
// as it was, and is refused all the same.
void test_change_across_segments_is_refused() {
    const cpress::Codec* codec = cpress::find_codec(std::string_view{"words6"});
    CHECK(codec != nullptr);
    if (codec == nullptr) return;
    const cpress::Bytes text = sample_text(codec::kProfileBlockBytes);
    const cpress::Bytes noise = random_bytes(codec::kProfileBlockBytes, 0x5E6);
    // Text, noise and the text again, with a "tHe", which is no word, in the
    // first text or the second.
    const auto input = [&](std::size_t changed_text) {
        cpress::Bytes bytes = text;
        bytes.insert(bytes.end(), noise.begin(), noise.end());
        bytes.insert(bytes.end(), text.begin(), text.end());
        const std::string_view the = "the ";
        const auto word = std::ranges::search(
            std::span(bytes).subspan(changed_text * 2 * codec::kProfileBlockBytes), the);
        CHECK(!word.empty());
        word[1] = 'H';
        return bytes;
    };
    ChangingSource source({input(0), input(0), input(1)});
    cpress::Bytes payload;
    codec::VectorSink sink(payload);
    CHECK(throws_error([&] { codec->encode_stream(source, input(0).size(), sink); }));
}

}  // namespace

void run_stream_tests() {
    try {
        test_crc32_in_pieces();
        test_files_and_buffers_agree();
        test_out_of_memory_is_an_error();
        test_impossible_archive_size_is_an_error();
        test_block_edges_change_nothing();
        test_bitwise_block_edges_change_nothing();
        test_changed_input_is_refused("words4");
        test_changed_input_is_refused("words6");
        test_change_across_segments_is_refused();
        test_more_than_a_block_through_files();
        test_bad_archive_leaves_nothing();
        test_taken_temporary_names_are_untouched();
        test_replaces_only_if_told();
        test_flush_that_cannot_open_is_no_error();
        test_stopped_run_leaves_nothing();
    } catch (const std::exception& e) {
        ++g_failures;
        std::cerr << "stream tests threw: " << e.what() << "\n";
    }
}

}  // namespace cpress::test
