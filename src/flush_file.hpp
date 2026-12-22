// flush_to_disk(): the step of writing a file safely that the standard
// library has no call for. Not part of the public API.
#pragma once

#include <filesystem>

namespace cpress::detail {

// Waits until the contents of `file`, already written and closed, are on
// the disk and not only in the operating system's cache. Throws Error if
// they cannot be put there.
void flush_to_disk(const std::filesystem::path& file);

}  // namespace cpress::detail
