// The operating-system calls behind flush_to_disk(): FlushFileBuffers on
// Windows, fsync elsewhere. Both flush the file, not the handle, so one
// opened here flushes what a stream wrote before.
#include "flush_file.hpp"

#include "cpress/cpress.hpp"

#include <filesystem>
#include <string>
#include <system_error>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace cpress::detail {
namespace {

// Throws Error for the `result` of a flush, unless it is success or says
// only that there is no such thing here.
void check_flushed(const std::filesystem::path& file, std::error_code result) {
    const bool cannot_flush =
        result == std::errc::invalid_argument || result == std::errc::function_not_supported ||
        result == std::errc::not_supported || result == std::errc::operation_not_supported;
    if (!result || cannot_flush) return;
    throw Error("cannot flush '" + file.string() + "' to disk: " + result.message());
}

}  // namespace

// Both open the file for writing: some systems flush no other handle.

#ifdef _WIN32

void flush_to_disk(const std::filesystem::path& file) {
    HANDLE handle = CreateFileW(file.c_str(), GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return;
    const DWORD error = FlushFileBuffers(handle) != 0 ? ERROR_SUCCESS : GetLastError();
    CloseHandle(handle);
    check_flushed(file, std::error_code(static_cast<int>(error), std::system_category()));
}

#else

void flush_to_disk(const std::filesystem::path& file) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): how POSIX declares it
    const int descriptor = ::open(file.c_str(), O_WRONLY | O_CLOEXEC);
    if (descriptor < 0) return;
    const int error = ::fsync(descriptor) == 0 ? 0 : errno;
    ::close(descriptor);
    check_flushed(file, std::error_code(error, std::generic_category()));
}

#endif

}  // namespace cpress::detail
