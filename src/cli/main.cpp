// cpress command-line tool.
#include "cpress/cpress.hpp"
#include "cpress/stream.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr std::string_view kVersion = CPRESS_VERSION;

void print_usage(std::ostream& os) {
    os << "cpress " << kVersion
       << " - lossless compressor\n"
          "\n"
          "usage:\n"
          "  cpress c <input> [output]    compress   (default output: <input>.cpz)\n"
          "  cpress d <archive> [output]  decompress (default output: <archive> without .cpz)\n"
          "  cpress info <archive>        show the archive header\n"
          "  cpress codecs                list available codecs\n"
          "\n"
          "options:\n"
          "  --codec <name>   codec to compress with (default: "
       << cpress::default_codec().name
       << ")\n"
          "  -f, --force      replace the output file if it exists\n"
          "  -h, --help       show this help\n"
          "  --version        show the version\n";
}

// Set by the first signal that asks the run to end, such as Ctrl-C: the
// flag the library watches, and which signal it was.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): a handler takes no arguments
std::atomic<bool> g_stop{false};
std::atomic<int> g_stop_signal{0};
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
static_assert(std::atomic<bool>::is_always_lock_free && std::atomic<int>::is_always_lock_free,
              "a signal handler may touch only lock-free atomics");

// Asks the run to end. The same signal again ends the process at once.
void on_stop_signal(int signal) {
    g_stop_signal = signal;
    g_stop = true;
    std::signal(signal, SIG_DFL);
}

// From here on, a signal that would kill the process ends the run as a
// failure does, so that the temporary file is removed. A signal the caller
// has it ignore, as nohup does, stays ignored.
void stop_on_signals() {
    constexpr auto kSignals = std::to_array<int>({
        SIGINT,
        SIGTERM,
#ifdef SIGHUP
        SIGHUP,
#endif
#ifdef SIGBREAK  // Ctrl-Break, on Windows
        SIGBREAK,
#endif
    });
    for (const int signal : kSignals) {
        if (std::signal(signal, SIG_IGN) != SIG_IGN) std::signal(signal, &on_stop_signal);
    }
}

// If a signal asked the run to end, dies of it, now that the run has
// cleaned up, or had finished already: a shell running a loop stops the
// loop only if it sees that.
void die_of_stop_signal() {
    if (g_stop_signal == 0) return;
    std::cout.flush();
    std::signal(g_stop_signal, SIG_DFL);
    std::raise(g_stop_signal);
}

struct UsageError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Options {
    std::string command;
    std::vector<std::string> paths;
    std::string codec{cpress::default_codec().name};
    bool force = false;
};

Options parse(const std::vector<std::string>& args) {
    Options options;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "-f" || arg == "--force") {
            options.force = true;
        } else if (arg == "--codec") {
            if (i + 1 >= args.size()) throw UsageError("--codec needs a name");
            options.codec = args[++i];
        } else if (arg.size() > 1 && arg[0] == '-') {
            throw UsageError("unknown option '" + arg + "'");
        } else if (options.command.empty()) {
            options.command = arg;
        } else {
            options.paths.push_back(arg);
        }
    }
    return options;
}

double seconds_since(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

double percent(std::uint64_t part, std::uint64_t whole) {
    return whole == 0 ? 0.0 : 100.0 * static_cast<double>(part) / static_cast<double>(whole);
}

// Refuses an output that the run could not or must not write, before the
// work rather than after it. A symbolic link counts as itself, not as what
// it points to: it is what would be replaced.
void check_output(const fs::path& input, const fs::path& output, bool force) {
    std::error_code ec;
    const fs::file_status there = fs::symlink_status(output, ec);
    if (!fs::exists(there)) return;
    if (fs::equivalent(input, output, ec)) {
        throw cpress::Error("input and output are the same file");
    }
    if (!force) {
        throw cpress::Error("'" + output.string() + "' already exists (use -f to replace it)");
    }
    if (!fs::is_regular_file(there) && !fs::is_symlink(there)) {
        throw cpress::Error("cannot replace '" + output.string() + "': not a regular file");
    }
}

// The header of the archive at `path`, read without the rest of the file:
// an archive can be larger than memory.
cpress::Header read_header_of(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw cpress::Error("cannot open '" + path.string() + "'");
    std::array<std::uint8_t, cpress::kHeaderSize> header{};
    file.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
    const auto count = static_cast<std::size_t>(file.gcount());
    return cpress::read_header(std::span(header).first(count));
}

void report(const fs::path& from, const fs::path& to, std::uint64_t from_size,
            std::uint64_t to_size, double seconds, std::string_view codec) {
    std::cout << from.string() << " -> " << to.string() << "\n  " << from_size << " -> " << to_size
              << " bytes (" << std::fixed << std::setprecision(2) << percent(to_size, from_size)
              << "%), " << seconds << " s, codec " << codec << "\n";
}

int run_compress(const Options& options) {
    if (options.paths.empty() || options.paths.size() > 2) {
        throw UsageError("c needs <input> and an optional [output]");
    }
    const cpress::Codec* codec = cpress::find_codec(std::string_view{options.codec});
    if (codec == nullptr) {
        throw UsageError("unknown codec '" + options.codec + "' (see: cpress codecs)");
    }

    const fs::path input = options.paths[0];
    fs::path output;
    if (options.paths.size() == 2) {
        output = options.paths[1];
    } else {
        output = input;
        output += std::string{cpress::kExtension};
    }
    check_output(input, output, options.force);

    // File to file: a codec that can stream never holds the input. The time
    // includes reading and writing the files.
    stop_on_signals();
    const auto start = Clock::now();
    cpress::compress_file(input, output, *codec, {.replace = options.force, .stop = &g_stop});
    const double seconds = seconds_since(start);

    report(input, output, fs::file_size(input), fs::file_size(output), seconds, codec->name);
    die_of_stop_signal();
    return 0;
}

int run_decompress(const Options& options) {
    if (options.paths.empty() || options.paths.size() > 2) {
        throw UsageError("d needs <archive> and an optional [output]");
    }

    const fs::path input = options.paths[0];
    fs::path output;
    if (options.paths.size() == 2) {
        output = options.paths[1];
    } else if (input.extension() == fs::path{std::string{cpress::kExtension}}) {
        output = input;
        output.replace_extension();
    } else {
        output = input;
        output += ".out";
    }
    check_output(input, output, options.force);

    stop_on_signals();
    const auto start = Clock::now();
    cpress::decompress_file(input, output, {.replace = options.force, .stop = &g_stop});
    const double seconds = seconds_since(start);

    const cpress::Header header = read_header_of(input);
    const cpress::Codec* codec = cpress::find_codec(header.codec_id);
    report(input, output, fs::file_size(input), fs::file_size(output), seconds,
           codec != nullptr ? codec->name : std::string_view{"?"});
    die_of_stop_signal();
    return 0;
}

int run_info(const Options& options) {
    if (options.paths.size() != 1) {
        throw UsageError("info needs exactly one <archive>");
    }
    const fs::path archive = options.paths[0];
    const cpress::Header header = read_header_of(archive);
    const cpress::Codec* codec = cpress::find_codec(header.codec_id);
    const std::uint64_t archive_size = fs::file_size(archive);

    std::cout << "format version  " << static_cast<int>(header.version) << "\n"
              << "codec           " << static_cast<int>(header.codec_id) << " ("
              << (codec != nullptr ? codec->name : std::string_view{"unknown"}) << ")\n"
              << "original size   " << header.original_size << " bytes\n"
              << "archive size    " << archive_size << " bytes (" << std::fixed
              << std::setprecision(2) << percent(archive_size, header.original_size) << "%)\n"
              << "crc32           " << std::hex << std::setw(8) << std::setfill('0') << header.crc32
              << "\n";
    return 0;
}

int run_codecs() {
    for (const cpress::Codec& codec : cpress::codecs()) {
        std::cout << static_cast<int>(codec.id) << "  " << codec.name << "  " << codec.summary
                  << "\n";
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> args(argv + 1, argv + argc);

    for (const std::string& arg : args) {
        if (arg == "-h" || arg == "--help") {
            print_usage(std::cout);
            return 0;
        }
        if (arg == "--version") {
            std::cout << "cpress " << kVersion << "\n";
            return 0;
        }
    }

    try {
        const Options options = parse(args);
        if (options.command == "c") return run_compress(options);
        if (options.command == "d") return run_decompress(options);
        if (options.command == "info") return run_info(options);
        if (options.command == "codecs") return run_codecs();
        if (options.command.empty()) throw UsageError("no command given");
        throw UsageError("unknown command '" + options.command + "'");
    } catch (const UsageError& e) {
        std::cerr << "cpress: " << e.what() << "\n\n";
        print_usage(std::cerr);
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "cpress: " << e.what() << "\n";
        die_of_stop_signal();
        return 1;
    }
}
