// flush_to_disk(): the step of writing a file safely that the standard
// library has no call for. Not part of the public API.
#pragma once

#include <filesystem>

namespace cpress::detail {

// Waits until the contents of `file`, already written and closed, are on
// the disk and not only in the operating system's cache. Throws Error if
// the disk did not take them. Where the file cannot be opened again, or its
// file system cannot flush, it does nothing: the file is complete, and the
// operating system will write it in its own time.
void flush_to_disk(const std::filesystem::path& file);

}  // namespace cpress::detail
