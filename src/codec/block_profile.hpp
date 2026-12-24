// What a block of input holds, told from counts of its bytes: codec 10
// codes text, x86 code and other binary data differently.
#pragma once

#include "cpress/cpress.hpp"

#include <cstddef>
#include <cstdint>

namespace cpress::codec {

// The values are part of the format (docs/stages/stage-13.md).
enum class Profile : std::uint8_t { Text = 0, Binary = 1, X86 = 2 };

// Profiles are chosen for blocks of this many bytes of input.
inline constexpr std::size_t kProfileBlockBytes = std::size_t{64} * 1024;

// The profile of `block`. A wrong guess costs compression, never data: a
// decoder reads the profile and does not guess.
[[nodiscard]] Profile profile_of(ByteView block) noexcept;

}  // namespace cpress::codec
