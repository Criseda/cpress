// cpress: public API.
//
// An archive is a 20-byte header and a codec's payload, little-endian:
//
//   offset  size  field
//   0       4     magic "CPRS"
//   4       1     format version
//   5       1     codec id
//   6       2     reserved, must be zero
//   8       8     original size in bytes
//   16      4     CRC-32 of the original data
//   20      ...   payload
//
// Payloads by codec id. "Coded bits" means arithmetic-coded bits, most
// significant first, then the coder's 4 flush bytes; the payload must be
// consumed exactly, and the original size may be at most 4096 times it
// (32,768 with a flag, 33,792 for itch). A level is one byte; any other
// value is corrupt, and the decoder allocates what the level calls for,
// whatever the original size.
//
//   id  name    payload                                       frozen
//   0   stored  the original bytes
//   1   order0  coded bits                                    v0.1
//   2   mix6    level 10-22, coded bits; 192 KiB-640.5 MiB    v0.2
//   3   mix9    level 10-23, coded bits; 4.3-980.4 MiB        v0.3
//   4   itch    level 10-23, coded bits of ITCH 5.0 messages  v0.5
//               without length prefix, or stray bytes
//               (docs/stages/stage-5.md); 12.3-376 MiB
//   5   words   level 10-25, the word stream's size (8        v1.1
//               bytes), the stream as coded bits.
//               The stream is the input with frequent words
//               replaced by codes (src/text/word_transform.hpp)
//               and must expand to the original size, n;
//               its size is at most 3n + 135;
//               4.3-4,228.4 MiB
//   6   words2  as words, but a byte may be coded as          v1.2
//               one flag, "it is the match's guess";
//               4.3-4,236.4 MiB
//   7   words3  as words2, with byte classes, no order 6;     v1.3
//               24.4-4,768.5 MiB
//   8   words4  as words3, with order 6, a second layer;      v1.4
//               160.5-5,416.5 MiB
//   9   words5  as words4, with run tables, level 10-22;      v1.5
//               161.1-1,426.0 MiB
//   10  words6  level 10-22, the stream's size (8 bytes),     not yet
//               the stream as coded bits. The stream is
//               segments of text, x86 code and other binary
//               (src/codec/segments.hpp); 161.3-1,434.2 MiB
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace cpress {

using Bytes = std::vector<std::uint8_t>;
using ByteView = std::span<const std::uint8_t>;

// Thrown for malformed archives, unknown codecs and I/O failures.
class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class ByteSource;  // cpress/stream.hpp
class ByteSink;

// ---------------------------------------------------------------- codecs

// A codec turns input bytes into a payload and back. Dispatch is once per
// file, so function pointers are enough.
struct Codec {
    std::uint8_t id;
    std::string_view name;
    std::string_view summary;
    // Appends the payload for `input` to `output`.
    void (*encode)(ByteView input, Bytes& output);
    // Appends the decoded bytes to `output`. `original_size` comes from an
    // untrusted header: never allocate from it without a sanity check.
    void (*decode)(ByteView payload, std::uint64_t original_size, Bytes& output);
    // The same two, a block at a time, or null for a codec that cannot
    // stream; they make and read the same payload. `size` is how many bytes
    // `input` gives, and a codec may rewind it.
    void (*encode_stream)(ByteSource& input, std::uint64_t size, ByteSink& output) = nullptr;
    void (*decode_stream)(ByteSource& payload, std::uint64_t payload_size,
                          std::uint64_t original_size, ByteSink& output) = nullptr;
};

std::span<const Codec> codecs() noexcept;
const Codec* find_codec(std::uint8_t id) noexcept;
const Codec* find_codec(std::string_view name) noexcept;
const Codec& default_codec() noexcept;

// ------------------------------------------------------------- container

inline constexpr std::array<std::uint8_t, 4> kMagic{'C', 'P', 'R', 'S'};
inline constexpr std::uint8_t kFormatVersion = 1;
inline constexpr std::size_t kHeaderSize = 20;
inline constexpr std::string_view kExtension = ".cpz";

struct Header {
    std::uint8_t version;
    std::uint8_t codec_id;
    std::uint64_t original_size;
    std::uint32_t crc32;
};

// Parses and validates the header. Throws Error if it is malformed.
Header read_header(ByteView archive);

// Returns a complete archive (header + payload) for `input`.
Bytes compress(ByteView input, const Codec& codec = default_codec());

// Returns the original data. Throws Error if the archive is malformed, the
// decoded data fails the size or checksum check, or memory runs out.
Bytes decompress(ByteView archive);

// ---------------------------------------------------------------- checksum

// CRC-32 (IEEE 802.3, reflected, polynomial 0xEDB88320). `previous`
// chains pieces: crc32(b, crc32(a)) is the CRC-32 of a then b.
std::uint32_t crc32(ByteView data, std::uint32_t previous = 0) noexcept;

}  // namespace cpress
