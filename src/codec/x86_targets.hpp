// The x86 step: rewrites the operands of calls and jumps in a block of x86
// code. The operand is a distance from the instruction, so calls of one
// function from different places look different; as absolute targets they
// are the same bytes, which contexts and matches can find.
//
// Rewritten: the four bytes after E8 or E9 (call, jump), or after 0F 80 to
// 0F 8F (conditional jumps), if the last of them is 0 or 255: a distance
// within 2^24 either way. The target is counted from the start of the
// input, modulo 2^25, and written high byte first, since its high bytes are
// the easier to predict; the last byte stays 0 or 255, which marks it.
//
// Rewritten operands can overlap, so the order matters: absolute goes from
// the last instruction to the first and relative back from the first to the
// last. Each step then undoes the latest one still standing, whatever the
// bytes.
//
// Technique: encode_exe in Matt Mahoney's paq8l (2007).
#pragma once

#include <cstdint>
#include <span>

namespace cpress::codec {

// Rewrites `block`, whose first byte is `position` bytes into the input.
void make_targets_absolute(std::span<std::uint8_t> block, std::uint64_t position) noexcept;

// Undoes make_targets_absolute() with the same `position`. Safe on any
// bytes.
void make_targets_relative(std::span<std::uint8_t> block, std::uint64_t position) noexcept;

}  // namespace cpress::codec
