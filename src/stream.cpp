// Streaming compression and decompression, file to file: each output is
// written to a temporary file and given its name only once it is whole.
#include "cpress/stream.hpp"

#include "checked_stream.hpp"
#include "codec/buffer_stream.hpp"
#include "container.hpp"
#include "cpress/cpress.hpp"
#include "cpress/io.hpp"
#include "flush_file.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <system_error>

namespace cpress {
namespace {

namespace fs = std::filesystem;

// Throws Error if the caller has set the flag that ends the run.
void check_stop(const std::atomic<bool>* stop) {
    if (stop != nullptr && *stop) throw Error("stopped before the output was complete");
}

// Passes on what another source gives, unless the run is to stop.
class StoppableSource final : public ByteSource {
public:
    StoppableSource(ByteSource& source, const std::atomic<bool>* stop) noexcept
        : source_(&source), stop_(stop) {}

    std::size_t read(std::span<std::uint8_t> buffer) override {
        check_stop(stop_);
        return source_->read(buffer);
    }

    void rewind() override {
        source_->rewind();
    }

private:
    ByteSource* source_;             // not owned
    const std::atomic<bool>* stop_;  // not owned; may be null
};

// A file written in order, replacing any that was there, unless the run is
// to stop.
class FileSink final : public ByteSink {
public:
    FileSink(const fs::path& path, const std::atomic<bool>* stop)
        : path_(path), file_(path, std::ios::binary | std::ios::trunc), stop_(stop) {
        if (!file_) throw Error("cannot create '" + path.string() + "'");
    }

    void write(ByteView bytes) override {
        check_stop(stop_);
        file_.write(reinterpret_cast<const char*>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size()));
        if (!file_) fail();
    }

    // Overwrites bytes already written, `offset` from the start, and leaves
    // the file ready to be closed.
    void rewrite(std::uint64_t offset, ByteView bytes) {
        file_.seekp(static_cast<std::streamoff>(offset));
        write(bytes);
    }

    // Closes the file. Throws Error if anything was not written.
    void close() {
        file_.close();
        if (!file_) fail();
    }

private:
    [[noreturn]] void fail() const {
        throw Error("write to '" + path_.string() + "' failed");
    }

    fs::path path_;
    std::ofstream file_;
    const std::atomic<bool>* stop_;  // not owned; may be null
};

// True if anything has the name, a broken symbolic link included.
bool is_taken(const fs::path& path) {
    std::error_code ignored;
    return fs::exists(fs::symlink_status(path, ignored));
}

// Creates a directory beside `output` to write in until the output is
// complete: `output` with ".cpress-tmp" and, if taken, a number. Creating
// it fails if the name exists, so it is this call's alone.
fs::path create_directory_beside(const fs::path& output) {
    constexpr int kTries = 100;
    for (int i = 0; i < kTries; ++i) {
        fs::path directory = output;
        directory += ".cpress-tmp";
        if (i > 0) directory += std::to_string(i);
        std::error_code ec;
        if (fs::create_directory(directory, ec)) return directory;
        if (!is_taken(directory)) {
            throw Error("cannot write '" + output.string() + "': " + ec.message());
        }
    }
    throw Error("cannot find a free temporary name beside '" + output.string() + "'");
}

// The temporary file an output is written as, in its own directory. Both
// are removed when it goes out of scope.
class TemporaryOutput {
public:
    explicit TemporaryOutput(const fs::path& output)
        : directory_(create_directory_beside(output)), file_(directory_ / "partial") {}
    // Owns a directory on disk: not copied, and removing it is the
    // destructor's job.
    TemporaryOutput(const TemporaryOutput&) = delete;
    TemporaryOutput& operator=(const TemporaryOutput&) = delete;
    TemporaryOutput(TemporaryOutput&&) = delete;
    TemporaryOutput& operator=(TemporaryOutput&&) = delete;
    ~TemporaryOutput() {
        std::error_code ignored;
        fs::remove(file_, ignored);
        fs::remove(directory_, ignored);
    }

    [[nodiscard]] const fs::path& file() const noexcept {
        return file_;
    }

    // Gives the complete file the name `output`. It is flushed first, so
    // that a power cut cannot leave the name on a file with bytes missing.
    // A flush can take seconds, so this is the last chance to stop.
    void publish(const fs::path& output, const FileOptions& options) const {
        detail::flush_to_disk(file_);
        check_stop(options.stop);
        if (!options.replace && link_to(output)) return;
        std::error_code ec;
        fs::rename(file_, output, ec);
        if (ec) throw Error("cannot write '" + output.string() + "': " + ec.message());
    }

private:
    // Gives the file `output` as a second name, which, unlike a rename,
    // fails if the name is taken: then throws Error. The destructor removes
    // the first name. False on a file system without hard links, such as
    // exFAT, where a file that appears between this and a rename is lost.
    [[nodiscard]] bool link_to(const fs::path& output) const {
        std::error_code ec;
        fs::create_hard_link(file_, output, ec);
        if (!ec) return true;
        if (is_taken(output)) throw Error("'" + output.string() + "' already exists");
        return false;
    }

    fs::path directory_;
    fs::path file_;
};

[[noreturn]] void throw_changed_size(const fs::path& input) {
    throw Error("'" + input.string() + "' changed size while it was being read");
}

}  // namespace

void compress_file(const fs::path& input, const fs::path& output, const Codec& codec,
                   const FileOptions& options) {
    const std::uint64_t size = detail::size_of_regular_file(input);
    const TemporaryOutput temporary(output);
    {
        FileSink archive(temporary.file(), options.stop);
        // The CRC-32 of the input is not known until it has been read, so
        // the header goes out with a zero in its place, which is put right
        // at the end.
        archive.write(detail::header_bytes(codec.id, size, 0));
        std::uint32_t crc = 0;
        if (codec.encode_stream != nullptr) {
            detail::FileSource source(input);
            StoppableSource stoppable(source, options.stop);
            codec.encode_stream(stoppable, size, archive);
            if (source.bytes() != size) throw_changed_size(input);
            crc = source.crc();
        } else {
            const Bytes data = read_file(input);
            if (data.size() != size) throw_changed_size(input);
            Bytes payload;
            codec.encode(data, payload);
            archive.write(payload);
            crc = crc32(data);
        }
        const auto header = detail::header_bytes(codec.id, size, crc);
        archive.rewrite(detail::kCrcOffset,
                        std::span(header).subspan(detail::kCrcOffset, detail::kCrcBytes));
        archive.close();
    }
    temporary.publish(output, options);
}

void decompress(ByteSource& archive, std::uint64_t archive_size, ByteSink& output) {
    std::array<std::uint8_t, kHeaderSize> head_bytes{};
    const Header header = read_header(codec::read_head(archive, archive_size, head_bytes));
    const Codec& codec = detail::codec_of(header);
    const std::uint64_t payload_size = archive_size - kHeaderSize;

    detail::ChecksumSink checked(output);
    detail::decode_within_memory([&] {
        if (codec.decode_stream != nullptr) {
            codec.decode_stream(archive, payload_size, header.original_size, checked);
            return;
        }
        if (header.original_size > std::numeric_limits<std::size_t>::max() ||
            payload_size > std::numeric_limits<std::size_t>::max()) {
            throw Error("archive is too large for this platform");
        }
        Bytes payload(static_cast<std::size_t>(payload_size));
        if (codec::read_fully(archive, payload) != payload.size()) {
            throw Error("the archive changed size while it was being read");
        }
        Bytes data;
        codec.decode(payload, header.original_size, data);
        checked.write(data);
    });
    if (checked.bytes() != header.original_size) {
        throw Error("corrupt archive: decoded size does not match the header");
    }
    if (checked.crc() != header.crc32) {
        throw Error("corrupt archive: checksum mismatch");
    }
}

void decompress(ByteView archive, ByteSink& output) {
    codec::SpanSource source(archive);
    decompress(source, archive.size(), output);
}

void decompress_file(const fs::path& archive, const fs::path& output, const FileOptions& options) {
    const std::uint64_t size = detail::size_of_regular_file(archive);
    detail::FileSource source(archive);
    const TemporaryOutput temporary(output);
    {
        FileSink data(temporary.file(), options.stop);
        decompress(source, size, data);
        data.close();
    }
    temporary.publish(output, options);
}

}  // namespace cpress
