// The word transform: choosing the code bytes and the dictionary, then
// forward() and inverse(). The stream's layout is in word_transform.hpp.
#include "text/word_transform.hpp"

#include "codec/buffer_stream.hpp"
#include "codec/input_window.hpp"
#include "cpress/stream.hpp"
#include "text/word_counts.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <numeric>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cpress::text {
namespace {

constexpr std::size_t kByteValues = 256;
constexpr std::uint8_t kLineFeed = '\n';

// Code bytes are chosen from the values kFirstCodeByte to 255, which are
// never ASCII.
constexpr std::uint8_t kFirstCodeByte = 128;
constexpr std::size_t kMaxCodeBytes = kByteValues - kFirstCodeByte;

// The flags are chosen from the control bytes, 0 to kControlBytes - 1,
// except tab, line feed and carriage return, which text is full of.
constexpr std::uint8_t kControlBytes = 32;

// The escape, the capital flag and the all-capitals flag, in that order.
constexpr std::size_t kFlagCount = 3;
using Flags = std::array<std::uint8_t, kFlagCount>;

[[nodiscard]] constexpr bool is_upper(std::uint8_t byte) noexcept {
    return byte >= 'A' && byte <= 'Z';
}
[[nodiscard]] constexpr bool is_lower(std::uint8_t byte) noexcept {
    return byte >= 'a' && byte <= 'z';
}
[[nodiscard]] constexpr bool is_letter(std::uint8_t byte) noexcept {
    return is_upper(byte) || is_lower(byte);
}
[[nodiscard]] constexpr std::uint8_t to_lower(std::uint8_t byte) noexcept {
    return is_upper(byte) ? static_cast<std::uint8_t>(byte + ('a' - 'A')) : byte;
}
[[nodiscard]] constexpr std::uint8_t to_upper(std::uint8_t byte) noexcept {
    return is_lower(byte) ? static_cast<std::uint8_t>(byte - ('a' - 'A')) : byte;
}

// How a word is written. Only a mixed one, such as "McDonald", is never
// coded: its case would need more than a flag.
enum class Case : std::uint8_t { Lower, Capital, Upper, Mixed };

[[nodiscard]] Case case_of(ByteView word) noexcept {
    const auto capitals = static_cast<std::size_t>(std::ranges::count_if(word, is_upper));
    if (capitals == 0) return Case::Lower;
    if (capitals == 1 && is_upper(word.front())) return Case::Capital;
    if (capitals == word.size()) return Case::Upper;
    return Case::Mixed;
}

// A run of letters the transform can code: the right length, and a case a
// flag can restore.
[[nodiscard]] bool codable(ByteView run) noexcept {
    return run.size() >= kMinWordLetters && run.size() <= kMaxWordLetters &&
           case_of(run) != Case::Mixed;
}

// A word's lower-case form, written into a buffer this owns, so that looking
// a word up costs no allocation.
class LowerCase {
public:
    [[nodiscard]] std::string_view of(ByteView word) noexcept {
        for (std::size_t i = 0; i < word.size(); ++i) {
            letters_[i] = static_cast<char>(to_lower(word[i]));
        }
        return {letters_.data(), word.size()};
    }

private:
    std::array<char, kMaxWordLetters> letters_{};
};

// Each dictionary word's index, searched with a string_view.
struct WordHash {
    using is_transparent = void;  // NOLINT(readability-identifier-naming): the standard's name
    [[nodiscard]] std::size_t operator()(std::string_view word) const noexcept {
        return std::hash<std::string_view>{}(word);
    }
};
using WordIndex = std::unordered_map<std::string, std::uint32_t, WordHash, std::equal_to<>>;

// The code bytes, flags and code lengths of one stream (K, B1, B2 in
// word_transform.hpp). A code is a number in base K, the code bytes its
// digits: B1 one-byte codes, B2 two-byte leads, and three-byte leads.
class Layout {
public:
    // `codes` ascending, and `one_byte_codes` + `two_byte_leads` at most
    // the number of codes.
    Layout(std::vector<std::uint8_t> codes, Flags flags, std::size_t one_byte_codes,
           std::size_t two_byte_leads)
        : codes_(std::move(codes)),
          escape_(flags[0]),
          capital_(flags[1]),
          upper_(flags[2]),
          one_byte_codes_(one_byte_codes),
          two_byte_leads_(two_byte_leads) {
        position_.fill(kNotACode);
        for (std::size_t i = 0; i < codes_.size(); ++i) {
            position_[codes_[i]] = static_cast<std::int16_t>(i);
        }
    }

    [[nodiscard]] const std::vector<std::uint8_t>& codes() const noexcept {
        return codes_;
    }
    [[nodiscard]] std::uint8_t escape() const noexcept {
        return escape_;
    }
    [[nodiscard]] std::uint8_t capital() const noexcept {
        return capital_;
    }
    [[nodiscard]] std::uint8_t upper() const noexcept {
        return upper_;
    }

    // K: the number of code bytes, and so the base codes are written in.
    [[nodiscard]] std::size_t code_count() const noexcept {
        return codes_.size();
    }
    // B1.
    [[nodiscard]] std::size_t one_byte_codes() const noexcept {
        return one_byte_codes_;
    }
    // B2.
    [[nodiscard]] std::size_t two_byte_leads() const noexcept {
        return two_byte_leads_;
    }
    // K - B1 - B2.
    [[nodiscard]] std::size_t three_byte_leads() const noexcept {
        return code_count() - one_byte_codes_ - two_byte_leads_;
    }
    // How many words have a code: a lead of a two-byte code is followed by
    // any of K digits, and a lead of a three-byte code by any of K * K.
    [[nodiscard]] std::size_t capacity() const noexcept {
        const std::size_t base = code_count();
        return one_byte_codes_ + (two_byte_leads_ * base) + (three_byte_leads() * base * base);
    }

    // The index of a code byte among the codes, or -1.
    [[nodiscard]] int position(std::uint8_t byte) const noexcept {
        return position_[byte];
    }
    // True for a byte the text can only hold escaped.
    [[nodiscard]] bool special(std::uint8_t byte) const noexcept {
        return position(byte) >= 0 || byte == escape_ || byte == capital_ || byte == upper_;
    }

    // Appends the code of word `index`, below capacity(): numbered through the
    // one-, two- and three-byte codes, in digit order.
    void append_code(std::size_t index, Bytes& out) const {
        const std::size_t base = code_count();
        if (index < one_byte_codes_) {
            out.push_back(codes_[index]);
            return;
        }
        index -= one_byte_codes_;
        if (index < two_byte_leads_ * base) {
            out.push_back(codes_[one_byte_codes_ + (index / base)]);
            out.push_back(codes_[index % base]);
            return;
        }
        index -= two_byte_leads_ * base;
        out.push_back(codes_[one_byte_codes_ + two_byte_leads_ + (index / (base * base))]);
        out.push_back(codes_[(index / base) % base]);
        out.push_back(codes_[index % base]);
    }

private:
    static constexpr std::int16_t kNotACode = -1;
    std::vector<std::uint8_t> codes_;
    std::uint8_t escape_;
    std::uint8_t capital_;
    std::uint8_t upper_;
    std::size_t one_byte_codes_;
    std::size_t two_byte_leads_;
    std::array<std::int16_t, kByteValues> position_{};
};

// How often each byte value occurs in an input.
using Occurrences = std::array<std::uint64_t, kByteValues>;

// The `count` of `candidates` that occur least, by `occurrences`; among
// equals, the one earlier in `candidates`.
[[nodiscard]] std::vector<std::uint8_t> rarest(const Occurrences& occurrences,
                                               std::vector<std::uint8_t> candidates,
                                               std::size_t count) {
    std::ranges::stable_sort(candidates, [&](std::uint8_t a, std::uint8_t b) {
        return occurrences[a] < occurrences[b];
    });
    candidates.resize(count);
    return candidates;
}

[[nodiscard]] Layout choose_layout(const Occurrences& occurrences) {
    std::vector<std::uint8_t> high(kMaxCodeBytes);
    std::iota(high.begin(), high.end(), kFirstCodeByte);
    std::vector<std::uint8_t> control;
    for (std::uint8_t byte = 0; byte < kControlBytes; ++byte) {
        if (byte != '\t' && byte != '\n' && byte != '\r') control.push_back(byte);
    }

    std::vector<std::uint8_t> codes = rarest(occurrences, std::move(high), kCodeBytes);
    std::ranges::sort(codes);
    const std::vector<std::uint8_t> flags = rarest(occurrences, std::move(control), kFlagCount);
    return {std::move(codes), {flags[0], flags[1], flags[2]}, kOneByteCodes, kTwoByteLeads};
}

// The dictionary: words seen at least kMinCount times, as many as there are
// codes, commonest first, alphabetical within a code length. Ties go to the
// alphabetically first, so only the input decides.
[[nodiscard]] std::vector<std::string> choose_words(const WordCounts& counts,
                                                    const Layout& layout) {
    struct Counted {
        std::string_view word;
        std::uint64_t count = 0;
    };
    std::vector<Counted> frequent;
    counts.for_each([&](std::string_view word, std::uint64_t count) {
        if (count >= kMinCount) frequent.push_back({.word = word, .count = count});
    });
    std::ranges::sort(frequent, [](const Counted& a, const Counted& b) {
        return a.count != b.count ? a.count > b.count : a.word < b.word;
    });
    frequent.resize(std::min(frequent.size(), layout.capacity()));

    std::vector<std::string> words;
    words.reserve(frequent.size());
    for (const Counted& entry : frequent) words.emplace_back(entry.word);
    const std::size_t one_byte_end = std::min(words.size(), layout.one_byte_codes());
    const std::size_t two_byte_end =
        std::min(words.size(), one_byte_end + (layout.two_byte_leads() * layout.code_count()));
    const auto at = [&](std::size_t n) { return words.begin() + static_cast<std::ptrdiff_t>(n); };
    std::sort(at(0), at(one_byte_end));
    std::sort(at(one_byte_end), at(two_byte_end));
    std::sort(at(two_byte_end), words.end());
    return words;
}

// Writes the layout at the head of the stream; read_layout() reads it.
void write_layout(const Layout& layout, Bytes& out) {
    out.push_back(static_cast<std::uint8_t>(layout.code_count() - 1));
    out.insert(out.end(), layout.codes().begin(), layout.codes().end());
    out.push_back(layout.escape());
    out.push_back(layout.capital());
    out.push_back(layout.upper());
    out.push_back(static_cast<std::uint8_t>(layout.one_byte_codes()));
    out.push_back(static_cast<std::uint8_t>(layout.two_byte_leads()));
}

// Writes the dictionary after the layout; read_words() reads it.
void write_words(const std::vector<std::string>& words, Bytes& out) {
    for (const std::string& word : words) {
        out.insert(out.end(), word.begin(), word.end());
        out.push_back(kLineFeed);
    }
    out.push_back(kLineFeed);
}

// What the transform sees: a non-letter byte, a run of letters short enough
// to be a word, or a piece of one too long.
struct Piece {
    enum class Kind : std::uint8_t { Other, Word, LongRun };
    Kind kind = Kind::Other;
    ByteView bytes;  // valid until the next piece is asked for
};

// An input as pieces, read a block at a time.
class Pieces {
public:
    // `block_bytes` is at least kLookahead.
    Pieces(ByteSource& input, std::size_t block_bytes) : window_(input, block_bytes, kLookahead) {}

    // The next piece; one with no bytes at the end of the input.
    [[nodiscard]] Piece next() {
        const ByteView ahead = window_.ahead();
        if (ahead.empty()) return {};
        const auto letters =
            static_cast<std::size_t>(std::ranges::find_if_not(ahead, is_letter) - ahead.begin());
        if (letters == 0) {
            in_long_run_ = false;
            return take(Piece::Kind::Other, ahead.first(1));
        }
        // The window holds kLookahead bytes unless the input ends sooner,
        // so a run of up to kMaxWordLetters ends inside it.
        if (in_long_run_ || letters > kMaxWordLetters) {
            in_long_run_ = true;
            return take(Piece::Kind::LongRun, ahead.first(letters));
        }
        return take(Piece::Kind::Word, ahead.first(letters));
    }

    // How many bytes of input the pieces so far have held.
    [[nodiscard]] std::uint64_t bytes() const noexcept {
        return bytes_;
    }

private:
    // The longest word and the byte after it, which shows that it ended.
    static constexpr std::size_t kLookahead = kMaxWordLetters + 1;

    Piece take(Piece::Kind kind, ByteView bytes) {
        window_.advance(bytes.size());
        bytes_ += bytes.size();
        return {.kind = kind, .bytes = bytes};
    }

    codec::detail::InputWindow window_;
    bool in_long_run_ = false;  // the last piece was letters of a long run
    std::uint64_t bytes_ = 0;
};

// Writes the stream's form of `piece`.
void write_piece(const Layout& layout, const WordIndex& code_of, LowerCase& lower,
                 const Piece& piece, Bytes& out) {
    const ByteView run = piece.bytes;
    switch (piece.kind) {
        case Piece::Kind::Other:
            if (layout.special(run.front())) out.push_back(layout.escape());
            out.push_back(run.front());
            return;
        case Piece::Kind::Word:
            if (const auto found = codable(run) ? code_of.find(lower.of(run)) : code_of.end();
                found != code_of.end()) {
                const Case word_case = case_of(run);
                if (word_case == Case::Capital) out.push_back(layout.capital());
                if (word_case == Case::Upper) out.push_back(layout.upper());
                layout.append_code(found->second, out);
                return;
            }
            break;
        case Piece::Kind::LongRun:
            break;
    }
    out.insert(out.end(), run.begin(), run.end());  // letters are never special
}

// Reads a transformed stream a block at a time; every read is checked.
class Reader {
public:
    Reader(ByteSource& stream, std::size_t block_bytes) : stream_(&stream), buffer_(block_bytes) {}

    // True once the stream has ended and every byte of it has been read.
    [[nodiscard]] bool done() {
        return position_ == end_ && !refill();
    }
    [[nodiscard]] std::uint8_t next(std::string_view inside) {
        if (done()) {
            throw Error("corrupt archive: the word stream ends inside " + std::string(inside));
        }
        return buffer_[position_++];
    }

private:
    // Reads the next block. False at the end of the stream.
    bool refill() {
        end_ = stream_->read(buffer_);
        position_ = 0;
        return end_ != 0;
    }

    ByteSource* stream_;  // not owned
    Bytes buffer_;
    std::size_t position_ = 0;  // of the next byte to read, in buffer_
    std::size_t end_ = 0;       // of the bytes read, in buffer_
};

[[noreturn]] void corrupt(std::string_view what) {
    throw Error("corrupt archive: " + std::string(what));
}

[[nodiscard]] Layout read_layout(Reader& in) {
    const std::size_t code_count = std::size_t{in.next("the layout")} + 1;
    if (code_count > kMaxCodeBytes) {
        corrupt("the word stream has more than " + std::to_string(kMaxCodeBytes) + " code bytes");
    }
    std::vector<std::uint8_t> codes;
    for (std::size_t i = 0; i < code_count; ++i) {
        const std::uint8_t code = in.next("the layout");
        if (code < kFirstCodeByte || (!codes.empty() && code <= codes.back())) {
            corrupt("the word stream's code bytes are not ascending values of " +
                    std::to_string(kFirstCodeByte) + " or more");
        }
        codes.push_back(code);
    }
    Flags flags{};
    for (std::size_t i = 0; i < flags.size(); ++i) {
        flags[i] = in.next("the layout");
        if (flags[i] >= kFirstCodeByte || is_letter(flags[i])) {
            corrupt("a word stream flag is a letter or a code byte");
        }
        for (std::size_t j = 0; j < i; ++j) {
            if (flags[i] == flags[j]) corrupt("two word stream flags are the same byte");
        }
    }
    const std::size_t one_byte_codes = in.next("the layout");
    const std::size_t two_byte_leads = in.next("the layout");
    if (one_byte_codes + two_byte_leads > code_count) {
        corrupt("the word stream's code lengths exceed its code bytes");
    }
    return {std::move(codes), flags, one_byte_codes, two_byte_leads};
}

// The dictionary. A word longer than kMaxWordLetters is refused as soon as
// it is, so no word holds more.
[[nodiscard]] std::vector<std::string> read_words(Reader& in, const Layout& layout) {
    std::vector<std::string> words;
    for (;;) {
        std::uint8_t byte = in.next("the dictionary");
        if (byte == kLineFeed) return words;
        std::string word;
        while (byte != kLineFeed) {
            if (!is_lower(byte)) corrupt("a dictionary word is not lower-case letters");
            if (word.size() == kMaxWordLetters) corrupt("a dictionary word is too long");
            word.push_back(static_cast<char>(byte));
            byte = in.next("the dictionary");
        }
        if (word.size() < kMinWordLetters) corrupt("a dictionary word is too short");
        if (words.size() == layout.capacity()) corrupt("the dictionary has more words than codes");
        words.push_back(std::move(word));
    }
}

// The index of the word whose code starts with `lead`, a code byte: the
// inverse of Layout::append_code().
[[nodiscard]] std::size_t read_code(Reader& in, const Layout& layout, std::uint8_t lead) {
    const auto digit = [&](std::uint8_t byte) {
        const int position = layout.position(byte);
        if (position < 0) corrupt("a word code continues with a byte that is not a code byte");
        return static_cast<std::size_t>(position);
    };
    const std::size_t base = layout.code_count();
    const std::size_t one_byte = layout.one_byte_codes();
    const std::size_t two_byte_leads = layout.two_byte_leads();

    const std::size_t first = digit(lead);
    if (first < one_byte) return first;
    if (first < one_byte + two_byte_leads) {
        const std::size_t second = digit(in.next("a word code"));
        return one_byte + ((first - one_byte) * base) + second;
    }
    const std::size_t second = digit(in.next("a word code"));
    const std::size_t third = digit(in.next("a word code"));
    return one_byte + (two_byte_leads * base) +
           ((first - one_byte - two_byte_leads) * base * base) + (second * base) + third;
}

}  // namespace

struct Dictionary::Choice {
    Layout layout;
    std::vector<std::string> words;
    WordIndex code_of;  // each word's index in `words`
};

std::unique_ptr<const Dictionary::Choice> Dictionary::choose(ByteSource& input,
                                                             std::size_t block_bytes) {
    Occurrences occurrences{};
    WordCounts counts;
    LowerCase lower;
    Pieces pieces(input, block_bytes);
    for (Piece piece = pieces.next(); !piece.bytes.empty(); piece = pieces.next()) {
        for (const std::uint8_t byte : piece.bytes) ++occurrences[byte];
        if (piece.kind != Piece::Kind::Word || !codable(piece.bytes)) continue;
        counts.add(lower.of(piece.bytes));
    }

    Layout layout = choose_layout(occurrences);
    std::vector<std::string> words = choose_words(counts, layout);
    WordIndex code_of;
    code_of.reserve(words.size());
    for (std::size_t i = 0; i < words.size(); ++i) {
        code_of.emplace(words[i], static_cast<std::uint32_t>(i));
    }
    return std::make_unique<const Choice>(std::move(layout), std::move(words), std::move(code_of));
}

Dictionary::Dictionary(ByteSource& input, std::size_t block_bytes) {
    try {
        choice_ = choose(input, block_bytes);
    } catch (const std::bad_alloc&) {
        throw Error("not enough memory to count the input's words");
    }
}

Dictionary::~Dictionary() = default;

std::uint64_t Dictionary::forward(ByteSource& input, ByteSink& stream,
                                  std::size_t block_bytes) const {
    // The layout and dictionary go in a vector of their own: after a
    // reserve(), GCC 15 wrongly warns (-Wfree-nonheap-object), and warnings
    // are errors in CI.
    Bytes head;
    write_layout(choice_->layout, head);
    write_words(choice_->words, head);
    stream.write(head);
    return forward_text(input, stream, block_bytes);
}

std::uint64_t Dictionary::forward_text(ByteSource& input, ByteSink& stream,
                                       std::size_t block_bytes) const {
    codec::OutputBlocks out(stream, block_bytes);
    LowerCase lower;
    Pieces pieces(input, block_bytes);
    for (Piece piece = pieces.next(); !piece.bytes.empty(); piece = pieces.next()) {
        write_piece(choice_->layout, choice_->code_of, lower, piece, out.block());
        out.pass_on();
    }
    out.flush();
    return pieces.bytes();
}

Bytes forward(ByteView input) {
    codec::SpanSource source(input);
    const Dictionary dictionary(source);
    source.rewind();
    Bytes stream;
    codec::VectorSink sink(stream);
    static_cast<void>(dictionary.forward(source, sink));
    return stream;
}

std::uint64_t max_stream_size(std::uint64_t original_size) noexcept {
    // K, the code bytes, the flags, B1 and B2; then the line feed that ends
    // the dictionary.
    constexpr std::uint64_t kMostLayoutBytes = 1 + kMaxCodeBytes + kFlagCount + 2;
    constexpr std::uint64_t kMostFixedBytes = kMostLayoutBytes + 1;

    // In the text, two for each byte of input: an escape and the byte, or a
    // flag and a three-byte code for a word of two letters or more.
    constexpr std::uint64_t kMostTextBytes = 2;
    static_assert(1 + 3 <= kMostTextBytes * kMinWordLetters);
    // In the dictionary, less than one: a word and its line feed, for a word
    // the input holds at least kMinCount times.
    constexpr std::uint64_t kMostDictionaryBytes = 1;
    static_assert(kMinWordLetters + 1 <= kMostDictionaryBytes * kMinCount * kMinWordLetters);

    constexpr std::uint64_t kMostPerByte = kMostTextBytes + kMostDictionaryBytes;
    constexpr std::uint64_t kLargest = std::numeric_limits<std::uint64_t>::max();
    if (original_size > (kLargest - kMostFixedBytes) / kMostPerByte) return kLargest;
    return kMostFixedBytes + (kMostPerByte * original_size);
}

struct Inverse::Words {
    Layout layout;
    std::vector<std::string> words;
};

Inverse::Inverse() = default;
Inverse::~Inverse() = default;

void Inverse::expand(ByteSource& transformed, std::uint64_t original_size, ByteSink& output,
                     std::size_t block_bytes) {
    Reader in(transformed, block_bytes);
    if (words_ == nullptr) {
        Layout layout = read_layout(in);
        std::vector<std::string> words = read_words(in, layout);
        words_ = std::make_unique<const Words>(std::move(layout), std::move(words));
    }
    const Layout& layout = words_->layout;
    const std::vector<std::string>& words = words_->words;

    codec::OutputBlocks out(output, block_bytes);
    Bytes& block = out.block();
    std::uint64_t written = 0;
    const auto room_for = [&](std::size_t bytes) {
        if (bytes > original_size - written) {
            corrupt("the word stream expands to more than the original size");
        }
        written += bytes;
    };
    const auto write_word = [&](std::size_t index, Case word_case) {
        if (index >= words.size()) corrupt("a word code is past the end of the dictionary");
        const std::string& word = words[index];
        room_for(word.size());
        for (std::size_t i = 0; i < word.size(); ++i) {
            const auto letter = static_cast<std::uint8_t>(word[i]);
            const bool raise = word_case == Case::Upper || (word_case == Case::Capital && i == 0);
            block.push_back(raise ? to_upper(letter) : letter);
        }
    };

    while (!in.done()) {
        const std::uint8_t byte = in.next("the text");
        if (byte == layout.escape()) {
            room_for(1);
            block.push_back(in.next("an escape"));
        } else if (byte == layout.capital() || byte == layout.upper()) {
            const std::uint8_t lead = in.next("a flagged word");
            if (layout.position(lead) < 0) corrupt("a case flag is not followed by a word code");
            write_word(read_code(in, layout, lead),
                       byte == layout.capital() ? Case::Capital : Case::Upper);
        } else if (layout.position(byte) >= 0) {
            write_word(read_code(in, layout, byte), Case::Lower);
        } else {
            room_for(1);
            block.push_back(byte);
        }
        out.pass_on();
    }
    out.flush();
    if (written != original_size) corrupt("the word stream expands to less than the original size");
}

void inverse(ByteSource& transformed, std::uint64_t original_size, ByteSink& output,
             std::size_t block_bytes) {
    Inverse().expand(transformed, original_size, output, block_bytes);
}

void inverse(ByteView transformed, std::uint64_t original_size, Bytes& output) {
    // A stream byte stands for at most kMaxWordLetters output bytes, so this
    // reserves no more than the stream could fill, whatever the header says.
    const std::uint64_t at_most = static_cast<std::uint64_t>(transformed.size()) * kMaxWordLetters;
    output.reserve(output.size() + static_cast<std::size_t>(std::min(original_size, at_most)));
    codec::SpanSource source(transformed);
    codec::VectorSink sink(output);
    inverse(source, original_size, sink);
}

}  // namespace cpress::text
