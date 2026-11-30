// cpress: streaming. Compression and decompression file to file, for inputs
// too large to hold in memory, and the two interfaces a codec that can
// stream reads and writes through.
//
// The archive is the same bytes either way: compress_file() and compress()
// make identical archives of the same input with the same codec.
//
// A codec that can stream has Codec::encode_stream and decode_stream; one
// that cannot is run on whole buffers, so every codec works through the
// functions here.
#pragma once

#include "cpress/cpress.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>

namespace cpress {

// Bytes in order, a block at a time. The virtual call is per block, never
// per byte: a codec asks for about a megabyte at once.
class ByteSource {
public:
    ByteSource() = default;
    // An interface: used through a reference, never copied.
    ByteSource(const ByteSource&) = delete;
    ByteSource& operator=(const ByteSource&) = delete;
    ByteSource(ByteSource&&) = delete;
    ByteSource& operator=(ByteSource&&) = delete;
    virtual ~ByteSource() = default;

    // Fills as much of `buffer` as it can and returns how much. 0 means the
    // end; a short count does not. Throws Error on failure.
    virtual std::size_t read(std::span<std::uint8_t> buffer) = 0;

    // Starts again from the first byte, for a codec that reads its input
    // more than once. A source that can be read only once throws Error,
    // which is what this does unless a source says otherwise.
    virtual void rewind() {
        throw Error("this input can be read only once");
    }
};

class ByteSink {
public:
    ByteSink() = default;
    ByteSink(const ByteSink&) = delete;
    ByteSink& operator=(const ByteSink&) = delete;
    ByteSink(ByteSink&&) = delete;
    ByteSink& operator=(ByteSink&&) = delete;
    virtual ~ByteSink() = default;

    // Takes all of `bytes`. Throws Error on failure.
    virtual void write(ByteView bytes) = 0;
};

// Writes the archive of the file `input` to `output`, replacing any
// existing file. The input is read a block at a time if the codec can
// stream, as many times as the codec needs, and whole otherwise. Throws
// Error on failure, and then leaves no temporary file and any file that was
// at `output` as it was: the archive is written as a temporary file, in a
// new directory beside `output`, and renamed once it is complete.
//
// The rename replaces the file at `output`; it does not write into it. A
// symbolic link there becomes a regular file and its target is unchanged,
// other hard links to the old file keep the old contents, and the new file
// has the permissions of any new file.
void compress_file(const std::filesystem::path& input, const std::filesystem::path& output,
                   const Codec& codec = default_codec());

// Writes the original data of the file `archive` to `output`, replacing any
// existing file. The archive is read and the output written a block at a
// time if the codec can stream, and both are held whole otherwise. Throws
// Error if the archive is malformed or the decoded data fails the size or
// checksum check, and then leaves no output file and no temporary file: the
// data is written as a temporary file, in a new directory beside `output`,
// and renamed only once it has been checked. It replaces the file at
// `output` as compress_file() does.
void decompress_file(const std::filesystem::path& archive, const std::filesystem::path& output);

// Writes the original data of `archive` to `output`. Throws Error as
// decompress() does. The size and the checksum can only be checked at the
// end, so by then `output` has taken everything: a caller that must not
// keep bad data discards what it was given when this throws.
void decompress(ByteView archive, ByteSink& output);

// The same, for the `archive_size` bytes `archive` gives, read a block at a
// time if the codec can stream.
void decompress(ByteSource& archive, std::uint64_t archive_size, ByteSink& output);

}  // namespace cpress
