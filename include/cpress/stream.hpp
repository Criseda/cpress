// cpress: streaming. File-to-file compression and decompression for inputs
// too large for memory, and the interfaces a streaming codec reads and
// writes through. compress_file() and compress() make identical archives;
// a codec that cannot stream is run on whole buffers.
#pragma once

#include "cpress/cpress.hpp"

#include <atomic>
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

// What compress_file() and decompress_file() may do to a file that is at the
// output's name already, and a way to stop them.
struct FileOptions {
    // False leaves such a file as it was and throws Error. That is decided
    // when the output is complete, so it holds for a file that appears
    // during the run; a caller who wants to know sooner looks first.
    bool replace = true;
    // Unless null, a flag that another thread or a signal handler may set
    // to end the run with an Error, as any failure ends it. It is looked at
    // as each block is read or written, so a codec that cannot stream
    // finishes coding first, and just before the output gets its name.
    const std::atomic<bool>* stop = nullptr;
};

// Writes the archive of the file `input` to `output`. On failure throws
// Error and leaves `output` as it was: the archive is written as a
// temporary file beside it, flushed to disk, and given its name when
// complete. Replacing a file does not write into it: a symbolic link there
// becomes a regular file, and other hard links keep the old contents.
void compress_file(const std::filesystem::path& input, const std::filesystem::path& output,
                   const Codec& codec = default_codec(), const FileOptions& options = {});

// Writes the original data of the file `archive` to `output`, in the same
// way. Throws Error if the archive is malformed or the size or checksum is
// wrong, leaving no output: the data gets its name only once checked.
void decompress_file(const std::filesystem::path& archive, const std::filesystem::path& output,
                     const FileOptions& options = {});

// Writes the original data of `archive` to `output`. Throws Error as
// decompress() does, but only at the end, when `output` has taken
// everything: a caller must discard it then.
void decompress(ByteView archive, ByteSink& output);

// The same, for the `archive_size` bytes `archive` gives, read a block at a
// time if the codec can stream.
void decompress(ByteSource& archive, std::uint64_t archive_size, ByteSink& output);

}  // namespace cpress
