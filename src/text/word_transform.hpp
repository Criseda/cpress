// The word transform of codecs 5 to 10: a reversible rewrite of text that
// replaces frequent words with codes of one to three bytes, so the model
// codes fewer bytes and sees words as short tokens.
//
// A Dictionary reads the input once to count bytes and words (2 to 40 ASCII
// letters: lower case, capitalised or all capitals); forward() then writes:
//
//   size  field
//   1     K - 1, where K is the number of code bytes, 1 to 128
//   K     the code bytes, ascending, each 128 or more
//   1     the escape byte
//   1     the capital flag
//   1     the all-capitals flag
//   1     B1, the number of one-byte codes
//   1     B2, the number of lead bytes of two-byte codes; the other
//         K - B1 - B2 lead three-byte codes
//   ...   the dictionary: each word, lower case, then a line feed, in code
//         order; then one more line feed
//   ...   the text
//
// In the text a dictionary word is its code, numbered through the one-,
// two- and three-byte codes in order. A capitalised word is a flag then its
// lower-case code. Other bytes are themselves, escaped if they equal a code
// byte, a flag or the escape.
//
// Code bytes are the rarest of 128-255, which the model already treats as
// letters; flags and escape are the rarest control bytes. Words seen at
// least kMinCount times are kept, commonest first, alphabetical within a
// code length.
//
// Technique: word-replacing transforms (Skibiński, Grabowski and Deorowicz,
// 2005), with the dictionary built from the input, as mcm 0.83 does.
#pragma once

#include "codec/buffer_stream.hpp"
#include "cpress/cpress.hpp"
#include "cpress/stream.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace cpress::text {

// A word is 2 to kMaxWordLetters letters.
inline constexpr std::size_t kMinWordLetters = 2;
inline constexpr std::size_t kMaxWordLetters = 40;

// A word is in the dictionary if it occurs at least this often.
inline constexpr std::uint64_t kMinCount = 16;

// The layout forward() writes. inverse() reads whatever layout the stream
// states, within the limits above.
inline constexpr std::size_t kCodeBytes = 96;
inline constexpr std::size_t kOneByteCodes = 48;
inline constexpr std::size_t kTwoByteLeads = 40;

// What the transform decides from a first read: the code bytes, flags and
// dictionary. Both reads go a block at a time; the block size is a
// parameter only so tests can move block edges, and is at least
// kMaxWordLetters + 1.
class Dictionary {
public:
    // Reads `input` to its end and chooses from what it held. Memory grows
    // with the distinct words in it (text/word_counts.hpp); throws Error if
    // that runs out.
    explicit Dictionary(ByteSource& input, std::size_t block_bytes = codec::kBlockBytes);
    // Holds its choice through a pointer, so that this header need not show
    // how a choice is kept: the destructor is defined where that is.
    Dictionary(const Dictionary&) = delete;
    Dictionary& operator=(const Dictionary&) = delete;
    Dictionary(Dictionary&&) = delete;
    Dictionary& operator=(Dictionary&&) = delete;
    ~Dictionary();

    // Writes the transformed stream of what `input` has left, returning how
    // many bytes that was. Any input will do, not only the one counted.
    std::uint64_t forward(ByteSource& input, ByteSink& stream,
                          std::size_t block_bytes = codec::kBlockBytes) const;

    // The same without the layout and the dictionary: the text only, for a
    // further stream that shares them.
    std::uint64_t forward_text(ByteSource& input, ByteSink& stream,
                               std::size_t block_bytes = codec::kBlockBytes) const;

private:
    struct Choice;
    static std::unique_ptr<const Choice> choose(ByteSource& input, std::size_t block_bytes);

    std::unique_ptr<const Choice> choice_;
};

// The transformed stream of `input`, whole.
[[nodiscard]] Bytes forward(ByteView input);

// The most bytes forward() writes for an input of `original_size` bytes, or
// the largest number there is if that would not fit. A decoder refuses a
// larger stream before decoding it: a dictionary gives no output, so without
// this a small archive claiming no data could keep a decoder busy.
[[nodiscard]] std::uint64_t max_stream_size(std::uint64_t original_size) noexcept;

// inverse() for streams that share a layout and dictionary, which the first
// of them starts with: Dictionary::forward()'s, then forward_text()'s.
class Inverse {
public:
    Inverse();
    // As Dictionary does, holds what it read through a pointer.
    Inverse(const Inverse&) = delete;
    Inverse& operator=(const Inverse&) = delete;
    Inverse(Inverse&&) = delete;
    Inverse& operator=(Inverse&&) = delete;
    ~Inverse();

    // As inverse(), below, for the next stream.
    void expand(ByteSource& transformed, std::uint64_t original_size, ByteSink& output,
                std::size_t block_bytes = codec::kBlockBytes);

private:
    struct Words;
    std::unique_ptr<const Words> words_;  // null before the first stream
};

// Writes the bytes `transformed` stands for to `output`: exactly
// `original_size` of them. The stream is untrusted: anything malformed, or
// of the wrong size, throws Error before more than `original_size` bytes are
// written. Memory does not depend on the sizes.
void inverse(ByteSource& transformed, std::uint64_t original_size, ByteSink& output,
             std::size_t block_bytes = codec::kBlockBytes);

// The same on whole buffers, appending to `output`.
void inverse(ByteView transformed, std::uint64_t original_size, Bytes& output);

}  // namespace cpress::text
