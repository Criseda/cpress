// The framing of codec 10, which codes a file of any kind: the input is cut
// into segments of text, x86 code and other binary data, and each goes into
// one stream in the form that suits it. The payload is that of the word
// codecs (codec/levelled.hpp): the level, the stream's size, the stream as
// coded bits.
//
// The stream is segments, one after another, until they cover the input:
//
//   head     a number: 4 * the segment's blocks + its Profile
//            for text, another: how many bytes of stream follow
//   content  text    the word transform's text; the first text segment's
//                    starts with the layout and dictionary, for all of them
//            binary  the bytes
//            x86     the bytes, with branch targets absolute
//
// A block is kProfileBlockBytes of input, the last one shorter. A number is
// 7 bits a byte, lowest first; 128 is added to every byte but the last.
//
// Both directions stream. The encoder reads its input three times: to
// choose the profiles and the dictionary, to measure the stream, and to code
// it. It holds the list of segments; the decoder holds one at a time.
#pragma once

#include "codec/bitwise.hpp"
#include "codec/block_profile.hpp"
#include "codec/buffer_stream.hpp"
#include "codec/levelled.hpp"
#include "codec/x86_targets.hpp"
#include "cpress/cpress.hpp"
#include "cpress/stream.hpp"
#include "model/words6_model.hpp"
#include "text/word_transform.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

namespace cpress::codec {

// A model that is told what each segment holds.
template <typename Model>
concept SegmentModel = LevelledModel<Model> && requires(Model& model, model::Contents contents) {
    { model.switch_to(contents) } noexcept;
};

struct Segment {
    Profile profile = Profile::Text;
    std::uint64_t size = 0;          // bytes of input
    std::uint64_t content_size = 0;  // bytes of stream, without the head
    bool has_dictionary = false;     // the first text segment
};

namespace detail {

[[nodiscard]] constexpr model::Contents contents_of(Profile profile) noexcept {
    return profile == Profile::Text ? model::Contents::Text : model::Contents::Binary;
}

// ---- Segment heads ----

inline constexpr int kNumberBits = 7;  // in each byte
inline constexpr std::uint8_t kMoreFollows = 0x80;
inline constexpr std::size_t kMostNumberBytes = 9;  // 63 bits
inline constexpr std::size_t kMostHeadBytes = 2 * kMostNumberBytes;

inline constexpr int kProfileBits = 2;

inline void append_number(std::uint64_t number, Bytes& out) {
    assert(number >> (kNumberBits * kMostNumberBytes) == 0);
    for (; number >= kMoreFollows; number >>= kNumberBits) {
        out.push_back(static_cast<std::uint8_t>(number | kMoreFollows));
    }
    out.push_back(static_cast<std::uint8_t>(number));
}

inline std::uint64_t read_number(ByteSource& stream) {
    std::uint64_t number = 0;
    for (std::size_t i = 0; i < kMostNumberBytes; ++i) {
        std::array<std::uint8_t, 1> byte{};
        if (stream.read(byte) == 0) throw Error("corrupt archive: a segment's head is cut short");
        const std::uint64_t bits = byte[0] & (kMoreFollows - 1U);
        number |= bits << (kNumberBits * i);
        if (byte[0] < kMoreFollows) return number;
    }
    throw Error("corrupt archive: a number in a segment's head is too long");
}

[[nodiscard]] constexpr std::uint64_t blocks_in(std::uint64_t size) noexcept {
    return (size / kProfileBlockBytes) + (size % kProfileBlockBytes != 0 ? 1 : 0);
}

[[nodiscard]] inline Bytes head_of(const Segment& segment) {
    Bytes head;
    append_number(
        (blocks_in(segment.size) << kProfileBits) | static_cast<std::uint64_t>(segment.profile),
        head);
    if (segment.profile == Profile::Text) append_number(segment.content_size, head);
    return head;
}

// Reads the head of a segment of an input that has `input_left` bytes left,
// more than none. Untrusted: the segment is held to what is left. What a
// text segment's content claims is held to the stream by its reader.
inline Segment read_segment_head(ByteSource& stream, std::uint64_t input_left) {
    const std::uint64_t number = read_number(stream);
    const std::uint64_t blocks = number >> kProfileBits;
    const std::uint64_t profile = number & ((1U << kProfileBits) - 1);
    if (profile > static_cast<std::uint64_t>(Profile::X86)) {
        throw Error("corrupt archive: a segment is of no known profile");
    }
    if (blocks == 0 || blocks > blocks_in(input_left)) {
        throw Error("corrupt archive: a segment is empty or goes past the original size");
    }
    Segment segment{
        .profile = static_cast<Profile>(profile),
        .size = blocks == blocks_in(input_left) ? input_left : blocks * kProfileBlockBytes};
    segment.content_size = segment.profile == Profile::Text ? read_number(stream) : segment.size;
    return segment;
}

// The most bytes a stream has for an input of `original_size` bytes, or the
// largest number there is if that would not fit.
[[nodiscard]] inline std::uint64_t most_stream_bytes(std::uint64_t original_size) noexcept {
    const std::uint64_t contents = text::max_stream_size(original_size);
    const std::uint64_t heads = blocks_in(original_size) * kMostHeadBytes;
    return contents > std::numeric_limits<std::uint64_t>::max() - heads
               ? std::numeric_limits<std::uint64_t>::max()
               : contents + heads;
}

// ---- Segment contents ----

// An input as its text blocks only, for the dictionary to be chosen from.
// Reading it to its end reads the whole input and finds its segments.
class TextBlocks final : public ByteSource {
public:
    explicit TextBlocks(ByteSource& input) : input_(&input), block_(kProfileBlockBytes) {}

    std::size_t read(std::span<std::uint8_t> buffer) override {
        while (text_.empty()) {
            if (!next_block()) return 0;
        }
        const std::size_t count = std::min(buffer.size(), text_.size());
        std::ranges::copy(text_.first(count), buffer.begin());
        text_ = text_.subspan(count);
        return count;
    }

    // The segments of the blocks read so far, their content sizes not set.
    [[nodiscard]] const std::vector<Segment>& segments() const noexcept {
        return segments_;
    }

private:
    // Reads a block and adds it to the segments. False at the input's end.
    bool next_block() {
        const ByteView block = ByteView(block_).first(read_fully(*input_, block_));
        if (block.empty()) return false;
        const Profile profile = profile_of(block);
        if (segments_.empty() || segments_.back().profile != profile) {
            segments_.push_back(
                {.profile = profile,
                 .has_dictionary = profile == Profile::Text &&
                                   std::ranges::find(segments_, Profile::Text, &Segment::profile) ==
                                       segments_.end()});
        }
        segments_.back().size += block.size();
        if (profile == Profile::Text) text_ = block;
        return true;
    }

    ByteSource* input_;  // not owned
    Bytes block_;
    ByteView text_;  // what of block_ has not been given yet
    std::vector<Segment> segments_;
};

// Writes the text of a segment, which `input` gives, as the word transform
// has it. False if `input` ends first.
[[nodiscard]] inline bool write_text(const text::Dictionary& dictionary, const Segment& segment,
                                     ByteSource& input, ByteSink& stream) {
    PartSource part(input, segment.size);
    const std::uint64_t read = segment.has_dictionary ? dictionary.forward(part, stream)
                                                      : dictionary.forward_text(part, stream);
    return read == segment.size;
}

// Copies a segment of binary data, `position` bytes into the original data,
// a block at a time; an x86 segment's blocks are rewritten by `rewrite`, one
// direction of the x86 step. False if `source` ends first.
template <typename Rewrite>
[[nodiscard]] bool copy_binary(const Segment& segment, std::uint64_t position, ByteSource& source,
                               ByteSink& sink, const Rewrite& rewrite) {
    Bytes buffer(
        static_cast<std::size_t>(std::min<std::uint64_t>(segment.size, kProfileBlockBytes)));
    for (std::uint64_t done = 0; done < segment.size;) {
        const std::span<std::uint8_t> block = std::span(buffer).first(
            static_cast<std::size_t>(std::min<std::uint64_t>(segment.size - done, buffer.size())));
        if (read_fully(source, block) != block.size()) return false;
        if (segment.profile == Profile::X86) rewrite(block, position + done);
        sink.write(block);
        done += block.size();
    }
    return true;
}

// Writes the content of a segment, `position` bytes into the input, whose
// bytes `input` gives next.
inline void write_content(const text::Dictionary& dictionary, const Segment& segment,
                          std::uint64_t position, ByteSource& input, ByteSink& stream) {
    const bool whole = segment.profile == Profile::Text
                           ? write_text(dictionary, segment, input, stream)
                           : copy_binary(segment, position, input, stream, make_targets_absolute);
    if (!whole) throw_changed_input();
}

// Works out every segment's content size and returns the stream's. Reads
// the input again.
inline std::uint64_t measure(ByteSource& input, const text::Dictionary& dictionary,
                             std::vector<Segment>& segments) {
    std::uint64_t stream_size = 0;
    std::uint64_t position = 0;
    for (Segment& segment : segments) {
        CountingSink content;
        write_content(dictionary, segment, position, input, content);
        segment.content_size = content.bytes();
        stream_size += head_of(segment).size() + segment.content_size;
        position += segment.size;
    }
    return stream_size;
}

}  // namespace detail

// Every read must give the same bytes; one that gives more or fewer, or
// codes to another size, is noticed, since the input then changed in between.
template <SegmentModel Model, const std::string_view& Name>
void segments_encode_stream(ByteSource& input, std::uint64_t size, ByteSink& output) {
    detail::TextBlocks text_blocks(input);
    const text::Dictionary dictionary(text_blocks);
    std::vector<Segment> segments = text_blocks.segments();
    input.rewind();
    const std::uint64_t stream_size = detail::measure(input, dictionary, segments);
    input.rewind();

    const int level = Model::level_for_size(stream_size);
    auto predictor = make_levelled_model<Model, Name>(level);
    write_stream_head({.level = level, .stream_size = stream_size}, output);
    BitwiseSink coded(predictor, output);
    std::uint64_t position = 0;
    for (const Segment& segment : segments) {
        coded.write(detail::head_of(segment));
        coded.catch_up();
        predictor.switch_to(detail::contents_of(segment.profile));
        const std::uint64_t content_start = coded.bytes();
        detail::write_content(dictionary, segment, position, input, coded);
        // The head already gives this size, so the total alone will not do.
        if (coded.bytes() - content_start != segment.content_size) throw_changed_input();
        position += segment.size;
    }
    std::array<std::uint8_t, 1> beyond{};
    const bool grown = input.read(beyond) != 0;
    if (grown || position != size) throw_changed_input();
    coded.finish();
}

template <SegmentModel Model, const std::string_view& Name>
void segments_decode_stream(ByteSource& payload, std::uint64_t payload_size,
                            std::uint64_t original_size, ByteSink& output) {
    const StreamHead head = read_stream_head<Model, Name>(payload, payload_size,
                                                          detail::most_stream_bytes(original_size));
    auto predictor = make_levelled_model<Model, Name>(head.level);
    BitwiseDecoder stream(predictor, payload, payload_size - StreamHead::kBytes, head.stream_size);
    text::Inverse words;
    for (std::uint64_t position = 0; position < original_size;) {
        const Segment segment = detail::read_segment_head(stream, original_size - position);
        predictor.switch_to(detail::contents_of(segment.profile));
        if (segment.content_size > stream.left()) {
            throw Error("corrupt archive: a segment goes past the end of the stream");
        }
        PartSource content(stream, segment.content_size);
        if (segment.profile == Profile::Text) {
            words.expand(content, segment.size, output);
        } else if (!detail::copy_binary(segment, position, content, output,
                                        make_targets_relative)) {
            throw Error("corrupt archive: a segment is cut short");
        }
        position += segment.size;
    }
    if (stream.left() != 0) throw Error("corrupt archive: the stream has bytes left over");
    stream.finish();
}

// The same two on whole buffers.
template <SegmentModel Model, const std::string_view& Name>
void segments_encode(ByteView input, Bytes& output) {
    SpanSource source(input);
    VectorSink sink(output);
    segments_encode_stream<Model, Name>(source, input.size(), sink);
}

template <SegmentModel Model, const std::string_view& Name>
void segments_decode(ByteView payload, std::uint64_t original_size, Bytes& output) {
    SpanSource source(payload);
    VectorSink sink(output);
    segments_decode_stream<Model, Name>(source, payload.size(), original_size, sink);
}

}  // namespace cpress::codec
