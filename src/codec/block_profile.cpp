// Telling text, x86 code and other binary data apart by counting bytes.
#include "codec/block_profile.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace cpress::codec {
namespace {

// Text is at least this much of the bytes that are not zero. Zeros say
// nothing: tables of short strings, and UTF-16, are full of them.
constexpr std::size_t kLeastTextPercent = 90;

// Code has more than one likely call or jump in this many bytes.
constexpr std::size_t kMostBytesPerBranch = 256;

[[nodiscard]] constexpr bool is_text_byte(std::uint8_t byte) noexcept {
    return (byte >= 0x20 && byte < 0x7F) || byte == '\t' || byte == '\n' || byte == '\r';
}

// The length a UTF-8 sequence starting with `lead` should have, or 0 if no
// sequence of two bytes or more starts with it.
[[nodiscard]] constexpr std::size_t utf8_length(std::uint8_t lead) noexcept {
    if (lead < 0xC2 || lead > 0xF4) return 0;
    if (lead < 0xE0) return 2;
    return lead < 0xF0 ? 3 : 4;
}

[[nodiscard]] constexpr bool is_utf8_continuation(std::uint8_t byte) noexcept {
    return (byte & 0xC0) == 0x80;
}

// How many bytes at the start of `bytes`, which is not empty, are one
// character of text; 0 if they are none.
[[nodiscard]] std::size_t text_character(ByteView bytes) noexcept {
    if (is_text_byte(bytes.front())) return 1;
    const std::size_t length = utf8_length(bytes.front());
    if (length == 0 || length > bytes.size()) return 0;
    const ByteView rest = bytes.subspan(1, length - 1);
    return std::ranges::all_of(rest, is_utf8_continuation) ? length : 0;
}

[[nodiscard]] bool is_text(ByteView block) noexcept {
    std::size_t text = 0;
    for (std::size_t i = 0; i < block.size();) {
        const std::size_t length = text_character(block.subspan(i));
        text += length;
        i += std::max<std::size_t>(length, 1);
    }
    const auto zeros = static_cast<std::size_t>(std::ranges::count(block, std::uint8_t{0}));
    return text * 100 >= (block.size() - zeros) * kLeastTextPercent;
}

// x86's CALL and JMP, E8 and E9, take a 32-bit distance, low byte first. In
// code most distances are under 16 MB, so their top byte is 0 or 255.
[[nodiscard]] bool is_x86(ByteView block) noexcept {
    constexpr std::size_t kTopByte = 4;  // of the distance, from the opcode
    std::size_t opcodes = 0;
    std::size_t branches = 0;
    for (std::size_t i = 0; i + kTopByte < block.size(); ++i) {
        if ((block[i] & 0xFE) != 0xE8) continue;
        ++opcodes;
        const std::uint8_t top = block[i + kTopByte];
        if (top == 0 || top == 0xFF) ++branches;
    }
    return branches * kMostBytesPerBranch > block.size() && branches * 2 > opcodes;
}

}  // namespace

Profile profile_of(ByteView block) noexcept {
    if (is_text(block)) return Profile::Text;
    return is_x86(block) ? Profile::X86 : Profile::Binary;
}

}  // namespace cpress::codec
