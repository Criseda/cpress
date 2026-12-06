// cpress: streaming. File-to-file compression and decompression for inputs
// too large for memory, and the interfaces a streaming codec reads and
// writes through. compress_file() and compress() make identical archives;
// a codec that cannot stream is run on whole buffers.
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

// Writes the archive of the file `input` to `output`, replacing any file
// there. On failure throws Error and leaves `output` as it was: the archive
// is written as a temporary file beside it and renamed when complete. The
// rename replaces the file: a symbolic link there becomes a regular file,
// and other hard links keep the old contents.
void compress_file(const std::filesystem::path& input, const std::filesystem::path& output,
                   const Codec& codec = default_codec());

// Writes the original data of the file `archive` to `output`, replacing any
// file there. Throws Error if the archive is malformed or the size or
// checksum is wrong, leaving no output: the data is renamed into place only
// once checked.
void decompress_file(const std::filesystem::path& archive, const std::filesystem::path& output);

// Writes the original data of `archive` to `output`. Throws Error as
// decompress() does, but only at the end, when `output` has taken
// everything: a caller must discard it then.
void decompress(ByteView archive, ByteSink& output);

// The same, for the `archive_size` bytes `archive` gives, read a block at a
// time if the codec can stream.
void decompress(ByteSource& archive, std::uint64_t archive_size, ByteSink& output);

}  // namespace cpress
