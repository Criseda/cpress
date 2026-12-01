// PayloadWindow: a payload read a block at a time, for a coder::Decoder.
//
// The decoder reads its payload from a span, in the bit loop, where nothing
// may call a ByteSource. So decoding goes in steps, a byte or a message, and
// before each step top_up() makes sure the decoder has the bytes the step
// can read: if fewer than `margin` of the span are unread, it moves them to
// the front of its buffer, fills the rest from the source, and hands the
// decoder the new span (coder::Decoder::read_on()). A step reads at most
// kMostBytesPerDecision bytes for each decision it codes, so a margin of
// that many for each decision a step can code gives the decoder everything
// it would have read from the whole payload. Were a step ever to need more,
// the decoder would find the span's end, report an overrun and the archive
// would be refused, never misread.
//
// Memory: a block and the margin, or the payload and the margin if that is
// smaller.
#pragma once

#include "codec/buffer_stream.hpp"
#include "coder/arithmetic_coder.hpp"
#include "cpress/cpress.hpp"
#include "cpress/stream.hpp"

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>

namespace cpress::codec {

// Something that decodes from a span a step at a time, as coder::Decoder
// does, or a coder that holds one.
template <typename D>
concept ReadsOn = requires(D& decoder, ByteView window) {
    { decoder.unread() } -> std::same_as<std::size_t>;
    decoder.read_on(window);
};

class PayloadWindow {
public:
    // Reads the first block of the `size` bytes `source` gives. The source
    // must outlive this.
    PayloadWindow(ByteSource& source, std::uint64_t size, std::size_t margin,
                  std::size_t block_bytes = kBlockBytes)
        : source_(&source),
          size_(size),
          margin_(margin),
          buffer_(static_cast<std::size_t>(std::min<std::uint64_t>(size, block_bytes)) + margin) {
        fill(0);
    }

    // The payload's size.
    [[nodiscard]] std::uint64_t size() const noexcept {
        return size_;
    }

    // What has been read and not yet handed on, from the start: the span to
    // construct the decoder on.
    [[nodiscard]] ByteView bytes() const noexcept {
        return ByteView(buffer_).first(filled_);
    }

    // Before a step: hands `decoder` more of the payload if fewer than
    // `margin` bytes of its span are unread and the payload goes on.
    template <ReadsOn D>
    void top_up(D& decoder) {
        const std::size_t unread = decoder.unread();
        if (unread >= margin_ || read_ == size_) return;
        std::copy(buffer_.begin() + static_cast<std::ptrdiff_t>(filled_ - unread),
                  buffer_.begin() + static_cast<std::ptrdiff_t>(filled_), buffer_.begin());
        fill(unread);
        decoder.read_on(bytes());
    }

private:
    // Keeps the first `kept` bytes of the buffer and fills the rest with the
    // payload's next bytes, as many as fit or are left.
    void fill(std::size_t kept) {
        const auto wanted =
            static_cast<std::size_t>(std::min<std::uint64_t>(buffer_.size() - kept, size_ - read_));
        const std::size_t count = read_fully(*source_, std::span(buffer_).subspan(kept, wanted));
        if (count != wanted) throw Error("the archive changed size while it was being read");
        read_ += count;
        filled_ = kept + count;
    }

    ByteSource* source_;  // not owned
    std::uint64_t size_;
    std::size_t margin_;
    Bytes buffer_;
    std::size_t filled_ = 0;  // bytes of buffer_ that hold the payload
    std::uint64_t read_ = 0;  // bytes taken from the source
};

}  // namespace cpress::codec
