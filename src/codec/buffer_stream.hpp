// Blocks of bytes between a codec and a ByteSource or ByteSink: the
// streaming block size, filling a buffer from a source, a buffer as a
// source, part of a source as one, a vector as a sink, and output handed on
// a block at a time.
#pragma once

#include "cpress/cpress.hpp"
#include "cpress/stream.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

namespace cpress::codec {

// How much is read from a source or handed to a sink at once.
inline constexpr std::size_t kBlockBytes = std::size_t{1} << 20;

// Fills `buffer` from `source` unless the source ends first, and returns
// how much it filled: a source may give less than it is asked for and
// still have more.
inline std::size_t read_fully(ByteSource& source, std::span<std::uint8_t> buffer) {
    std::size_t filled = 0;
    while (filled < buffer.size()) {
        const std::size_t count = source.read(buffer.subspan(filled));
        if (count == 0) break;
        filled += count;
    }
    return filled;
}

// Reads the start of the `size` bytes `source` gives into `buffer`: as many
// as fit, and never more than `size`, so that a source holding more than
// it was said to cannot lengthen a short payload. Returns what was read.
inline ByteView read_head(ByteSource& source, std::uint64_t size, std::span<std::uint8_t> buffer) {
    const auto wanted = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), size));
    return buffer.first(read_fully(source, buffer.first(wanted)));
}

// Gives the bytes of a buffer, which must outlive it.
class SpanSource final : public ByteSource {
public:
    explicit SpanSource(ByteView bytes) noexcept : all_(bytes), left_(bytes) {}

    std::size_t read(std::span<std::uint8_t> buffer) override {
        const std::size_t count = std::min(buffer.size(), left_.size());
        std::ranges::copy(left_.first(count), buffer.begin());
        left_ = left_.subspan(count);
        return count;
    }

    void rewind() override {
        left_ = all_;
    }

private:
    ByteView all_;
    ByteView left_;  // what has not been given yet
};

// The next `size` bytes of another source, which must outlive it, or fewer
// if that one ends.
class PartSource final : public ByteSource {
public:
    PartSource(ByteSource& whole, std::uint64_t size) noexcept : whole_(&whole), left_(size) {}

    std::size_t read(std::span<std::uint8_t> buffer) override {
        const auto wanted = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), left_));
        const std::size_t count = wanted == 0 ? 0 : whole_->read(buffer.first(wanted));
        left_ -= count;
        return count;
    }

private:
    ByteSource* whole_;   // not owned
    std::uint64_t left_;  // how many of the bytes have not been given yet
};

// Appends what it is given to a vector, which must outlive it.
class VectorSink final : public ByteSink {
public:
    explicit VectorSink(Bytes& bytes) noexcept : bytes_(&bytes) {}

    void write(ByteView bytes) override {
        bytes_->insert(bytes_->end(), bytes.begin(), bytes.end());
    }

private:
    Bytes* bytes_;  // not owned
};

// Bytes on their way to a sink, handed over a block at a time.
class OutputBlocks {
public:
    OutputBlocks(ByteSink& sink, std::size_t block_bytes)
        : sink_(&sink), block_bytes_(block_bytes) {
        // A block and the little that one step, such as a message or a
        // word, adds before the block is handed over.
        block_.reserve(block_bytes + kSlackBytes);
    }

    // The bytes not yet handed over. Append to it, then call pass_on().
    [[nodiscard]] Bytes& block() noexcept {
        return block_;
    }

    // Hands the block over if it is full.
    void pass_on() {
        if (block_.size() >= block_bytes_) flush();
    }

    void flush() {
        sink_->write(block_);
        block_.clear();
    }

private:
    static constexpr std::size_t kSlackBytes = 4096;

    ByteSink* sink_;  // not owned
    std::size_t block_bytes_;
    Bytes block_;
};

}  // namespace cpress::codec
