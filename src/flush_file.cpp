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

[[noreturn]] void throw_not_flushed(const std::filesystem::path& file, std::error_code reason) {
    throw Error("cannot flush '" + file.string() + "' to disk: " + reason.message());
}

}  // namespace

#ifdef _WIN32

void flush_to_disk(const std::filesystem::path& file) {
    const auto last_error = [] {
        return std::error_code(static_cast<int>(GetLastError()), std::system_category());
    };
    HANDLE handle = CreateFileW(file.c_str(), GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) throw_not_flushed(file, last_error());
    const std::error_code result = FlushFileBuffers(handle) != 0 ? std::error_code() : last_error();
    CloseHandle(handle);
    if (result) throw_not_flushed(file, result);
}

#else

void flush_to_disk(const std::filesystem::path& file) {
    const auto last_error = [] { return std::error_code(errno, std::generic_category()); };
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): how POSIX declares it
    const int descriptor = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
    if (descriptor < 0) throw_not_flushed(file, last_error());
    const std::error_code result = ::fsync(descriptor) == 0 ? std::error_code() : last_error();
    ::close(descriptor);
    // invalid_argument: a file system with nothing to flush, which is no
    // reason to lose the file.
    if (result && result != std::errc::invalid_argument) throw_not_flushed(file, result);
}

#endif

}  // namespace cpress::detail
