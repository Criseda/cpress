// Calls and jumps between relative and absolute targets, in place.
#include "codec/x86_targets.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace cpress::codec {
namespace {

constexpr std::size_t kOperandBytes = 4;
constexpr std::size_t kLongestOpcode = 2;
constexpr std::size_t kLongestInstruction = kLongestOpcode + kOperandBytes;

// Targets are kept modulo 2^25: three bytes, and the bit that the marker
// byte, 0 or 255, stands for.
constexpr int kMarkedBit = 24;

// How many bytes of opcode a branch starting at `bytes` has, or 0 if it is
// not one that takes a 32-bit distance.
[[nodiscard]] constexpr std::size_t opcode_length(const std::uint8_t* bytes) noexcept {
    if ((bytes[0] & 0xFE) == 0xE8) return 1;
    if (bytes[0] == 0x0F && (bytes[1] & 0xF0) == 0x80) return 2;
    return 0;
}

[[nodiscard]] constexpr bool is_marker(std::uint8_t byte) noexcept {
    return byte == 0 || byte == 0xFF;
}

enum class Direction : std::uint8_t { ToAbsolute, ToRelative };

// Rewrites the instruction at `at` in `block`, if it is a branch. `position`
// is the block's in the input.
template <Direction To>
void rewrite(std::span<std::uint8_t> block, std::size_t at, std::uint64_t position) noexcept {
    const std::size_t opcode = opcode_length(&block[at]);
    if (opcode == 0) return;
    const std::span<std::uint8_t> operand = block.subspan(at + opcode, kOperandBytes);
    std::uint8_t& marker = operand[3];
    if (!is_marker(marker)) return;

    // Distances count from the end of the instruction. All modulo 2^32;
    // only the low 25 bits are kept.
    const auto end = static_cast<std::uint32_t>(position + at + opcode + kOperandBytes);
    const std::uint32_t marked = std::uint32_t{marker & 1U} << kMarkedBit;
    std::uint32_t value = 0;
    if constexpr (To == Direction::ToAbsolute) {
        value = marked | operand[0] | (std::uint32_t{operand[1]} << 8) |
                (std::uint32_t{operand[2]} << 16);
        value += end;
        operand[0] = static_cast<std::uint8_t>(value >> 16);
        operand[1] = static_cast<std::uint8_t>(value >> 8);
        operand[2] = static_cast<std::uint8_t>(value);
    } else {
        value = marked | operand[2] | (std::uint32_t{operand[1]} << 8) |
                (std::uint32_t{operand[0]} << 16);
        value -= end;
        operand[0] = static_cast<std::uint8_t>(value);
        operand[1] = static_cast<std::uint8_t>(value >> 8);
        operand[2] = static_cast<std::uint8_t>(value >> 16);
    }
    marker = ((value >> kMarkedBit) & 1) != 0 ? 0xFF : 0;
}

// How many places in `block` an instruction could start and still fit.
[[nodiscard]] constexpr std::size_t starts_in(std::span<const std::uint8_t> block) noexcept {
    return block.size() < kLongestInstruction ? 0 : block.size() - kLongestInstruction + 1;
}

}  // namespace

void make_targets_absolute(std::span<std::uint8_t> block, std::uint64_t position) noexcept {
    for (std::size_t at = starts_in(block); at-- > 0;) {
        rewrite<Direction::ToAbsolute>(block, at, position);
    }
}

void make_targets_relative(std::span<std::uint8_t> block, std::uint64_t position) noexcept {
    for (std::size_t at = 0; at < starts_in(block); ++at) {
        rewrite<Direction::ToRelative>(block, at, position);
    }
}

}  // namespace cpress::codec
