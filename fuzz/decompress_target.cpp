// The decoder's fuzz target. Whatever the bytes, decoding must give the
// original data or cpress::Error (docs/style.md, Errors); any other
// exception, crash, hang or sanitizer report is a bug. A streaming codec's
// archive is also decoded through its streaming decoder, and the two must
// agree.
#include "fuzz_target.hpp"

#include "codec/buffer_stream.hpp"
#include "cpress/cpress.hpp"
#include "cpress/stream.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <optional>
#include <span>
#include <string_view>

namespace {

using cpress::ByteView;

// Archives claiming more original bytes than this are skipped, as are word
// streams of codecs 5 to 9 claimed larger. Large claims are slow under the
// sanitizers and prove nothing more; tests/roundtrip.cpp tests the limits.
constexpr std::uint64_t kMaxClaimedBytes = std::uint64_t{64} * 1024;

// Archives stating a level above this are skipped: levels 10 to 12 test the
// hashing at three sizes, and higher ones only cost memory and time.
// tests/roundtrip.cpp tests the level check itself.
constexpr int kMaxFuzzedLevel = 12;

// From cpress.hpp: codecs 2 to 9 start their payload with the level, and
// codecs 5 to 9 follow it with the word stream's size, 8 bytes,
// little-endian.
constexpr std::uint8_t kFirstLevelledCodec = 2;
constexpr std::uint8_t kFirstWordsCodec = 5;
constexpr std::uint8_t kLastWordsCodec = 9;
constexpr std::size_t kStreamSizeOffset = 1;
constexpr std::size_t kStreamSizeBytes = 8;

// The word stream's size that `payload`, of codecs 5 to 9, claims; none if
// the payload ends first.
std::optional<std::uint64_t> claimed_stream_size(ByteView payload) {
    if (payload.size() < kStreamSizeOffset + kStreamSizeBytes) return std::nullopt;
    std::uint64_t size = 0;
    for (std::size_t i = 0; i < kStreamSizeBytes; ++i) {
        size |= std::uint64_t{payload[kStreamSizeOffset + i]} << (8 * i);
    }
    return size;
}

// True if decoding `archive` could cost more than the limits above allow.
// An archive whose header is malformed is never skipped: it is rejected
// before anything is allocated.
bool too_costly(ByteView archive) {
    cpress::Header header{};
    try {
        header = cpress::read_header(archive);
    } catch (const cpress::Error&) {
        return false;
    }
    if (header.original_size > kMaxClaimedBytes) return true;

    const ByteView payload = archive.subspan(cpress::kHeaderSize);
    if (header.codec_id < kFirstLevelledCodec || payload.empty()) return false;
    if (payload.front() > kMaxFuzzedLevel) return true;

    if (header.codec_id < kFirstWordsCodec || header.codec_id > kLastWordsCodec) return false;
    const std::optional<std::uint64_t> stream_size = claimed_stream_size(payload);
    return stream_size.has_value() && *stream_size > kMaxClaimedBytes;
}

// The data a decode gave, or none if it rejected the archive.
using Decoded = std::optional<cpress::Bytes>;

Decoded decode_whole(ByteView archive) {
    try {
        return cpress::decompress(archive);
    } catch (const cpress::Error&) {
        return std::nullopt;
    }
}

Decoded decode_to_sink(ByteView archive) {
    cpress::Bytes data;
    cpress::codec::VectorSink sink(data);
    try {
        cpress::decompress(archive, sink);
    } catch (const cpress::Error&) {
        return std::nullopt;
    }
    return data;
}

// True if `archive` names a codec with its own streaming decoder, which
// decode_to_sink() reaches and decode_whole() does not. For any other codec
// both reach the same decoder, so one decode is enough.
bool streams(ByteView archive) {
    try {
        const cpress::Codec* codec = cpress::find_codec(cpress::read_header(archive).codec_id);
        return codec != nullptr && codec->decode_stream != nullptr;
    } catch (const cpress::Error&) {
        return false;
    }
}

[[noreturn]] void fail(std::string_view what) {
    std::cerr << "cpress-fuzz: " << what << "\n";
    std::abort();
}

void check_decoder(ByteView archive) {
    const Decoded whole = decode_whole(archive);
    if (!streams(archive)) return;
    if (decode_to_sink(archive) != whole) {
        fail("decoding whole and decoding to a sink disagree");
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const ByteView archive(data, size);
    if (too_costly(archive)) return cpress::fuzz::kSkipped;
    try {
        check_decoder(archive);
    } catch (const std::exception& e) {
        std::cerr << "cpress-fuzz: " << e.what() << "\n";
        fail("the decoder threw something other than cpress::Error");
    } catch (...) {
        fail("the decoder threw something that is not a std::exception");
    }
    return cpress::fuzz::kTested;
}
