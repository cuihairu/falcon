#include <falcon/crash_reporter.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__) || (defined(__linux__) && __has_include(<execinfo.h>))
// musl (OpenWrt/alpine ipk) has no <execinfo.h>; gate on availability so the
// static musl build compiles, and fall back to a frames-less crash report.
#define FALCON_HAS_EXECINFO 1
#include <execinfo.h>
#endif
#endif

namespace falcon {
namespace {

namespace fs = std::filesystem;

std::mutex g_mutex;
CrashReporterConfig g_config;
bool g_installed = false;

#ifdef _WIN32
LPTOP_LEVEL_EXCEPTION_FILTER g_previous_filter = nullptr;
std::terminate_handler g_previous_terminate = nullptr;

std::wstring widen(const std::string& value) {
    // Crash reporter process names are ASCII identifiers; avoid locale-
    // dependent multi-byte conversion on the crash path.
    return std::wstring(value.begin(), value.end());
}

std::string timestamp() {
    const auto seconds = std::chrono::system_clock::to_time_t(
        std::chrono::system_clock::now());
    std::tm local{};
    ::localtime_s(&local, &seconds);
    char buffer[32] = {};
    std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", &local);
    return buffer;
}

void request_minidump() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_installed) return;

    std::error_code ec;
    fs::create_directories(g_config.report_directory, ec);
    if (ec) return;

    const auto dump = g_config.report_directory /
        (g_config.process_name + "-" + timestamp() + "-" +
         std::to_string(::GetCurrentProcessId()) + ".dmp");

    std::wstring command = L"\"" + g_config.handler_path.wstring() +
                           L"\" --pid " + std::to_wstring(::GetCurrentProcessId()) +
                           L" --output \"" + dump.wstring() + L"\" --process \"" +
                           widen(g_config.process_name) + L"\"";

    STARTUPINFOW startup{};
    PROCESS_INFORMATION process{};
    startup.cb = sizeof(startup);
    if (!::CreateProcessW(g_config.handler_path.c_str(), command.data(),
                          nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                          nullptr, nullptr, &startup, &process)) {
        return;
    }
    ::WaitForSingleObject(process.hProcess, 5000);
    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
}

LONG WINAPI exception_filter(EXCEPTION_POINTERS* pointers) {
    request_minidump();
    return g_previous_filter ? g_previous_filter(pointers)
                             : EXCEPTION_CONTINUE_SEARCH;
}

void terminate_handler() {
    request_minidump();
    if (g_previous_terminate) g_previous_terminate();
    std::abort();
}
#else
constexpr std::size_t kMaxPath = 4096;
constexpr std::size_t kMaxName = 128;

char g_report_dir[kMaxPath] = {};
char g_process_name[kMaxName] = {};
std::atomic_flag g_reporting = ATOMIC_FLAG_INIT;

const int kSignals[] = {SIGABRT, SIGSEGV, SIGILL, SIGFPE, SIGBUS};
constexpr std::size_t kSignalCount = sizeof(kSignals) / sizeof(kSignals[0]);
struct sigaction g_previous_actions[kSignalCount] = {};
volatile sig_atomic_t g_posix_installed = 0;

void copy_literal(char*& cursor, char* end, const char* value) {
    while (*value && cursor < end) *cursor++ = *value++;
}

void copy_uint(char*& cursor, char* end, unsigned long long value) {
    char digits[32];
    std::size_t count = 0;
    do {
        digits[count++] = static_cast<char>('0' + (value % 10));
        value /= 10;
    } while (value && count < sizeof(digits));
    while (count && cursor < end) *cursor++ = digits[--count];
}

void copy_hex(char*& cursor, char* end, unsigned long long value) {
    static const char kHex[] = "0123456789abcdef";
    char digits[32];
    std::size_t count = 0;
    do {
        digits[count++] = kHex[value & 0xF];
        value >>= 4;
    } while (value && count < sizeof(digits));
    if (cursor < end) *cursor++ = '0';
    if (cursor < end) *cursor++ = 'x';
    while (count && cursor < end) *cursor++ = digits[--count];
}

bool write_all(int fd, const char* data, std::size_t size) {
    std::size_t written = 0;
    while (written < size) {
        const ssize_t result = ::write(fd, data + written, size - written);
        if (result < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        written += static_cast<std::size_t>(result);
    }
    return true;
}

bool write_text(int fd, const char* value) {
    return write_all(fd, value, std::strlen(value));
}

const char* signal_name(int signal) {
    switch (signal) {
        case SIGABRT: return "SIGABRT";
        case SIGSEGV: return "SIGSEGV";
        case SIGILL: return "SIGILL";
        case SIGFPE: return "SIGFPE";
        case SIGBUS: return "SIGBUS";
        default: return "UNKNOWN";
    }
}

// Build the report file without terminating the caller so the serialization
// path can be exercised directly by unit tests on POSIX platforms.
void write_posix_crash_report(int signal) {
    char path[kMaxPath] = {};
    char* cursor = path;
    char* end = path + sizeof(path) - 1;
    copy_literal(cursor, end, g_report_dir);
    if (cursor > path && cursor[-1] != '/') copy_literal(cursor, end, "/");
    copy_literal(cursor, end, g_process_name);
    copy_literal(cursor, end, "-");
    copy_uint(cursor, end, static_cast<unsigned long long>(::time(nullptr)));
    copy_literal(cursor, end, "-");
    copy_uint(cursor, end, static_cast<unsigned long long>(::getpid()));
    copy_literal(cursor, end, ".json");
    *cursor = '\0';

    const int fd = ::open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd >= 0) {
        write_text(fd, "{\n  \"schema\": \"falcon-posix-crash/1\",\n");
#if defined(__linux__)
        write_text(fd, "  \"platform\": \"linux\",\n");
#elif defined(__APPLE__)
        write_text(fd, "  \"platform\": \"darwin\",\n");
#else
        write_text(fd, "  \"platform\": \"posix\",\n");
#endif
        write_text(fd, "  \"process\": \"");
        write_text(fd, g_process_name);
        write_text(fd, "\",\n  \"pid\": ");
        char number[64] = {};
        char* number_cursor = number;
        copy_uint(number_cursor, number + sizeof(number) - 1,
                  static_cast<unsigned long long>(::getpid()));
        write_all(fd, number, static_cast<std::size_t>(number_cursor - number));
        write_text(fd, ",\n  \"timestamp_epoch\": ");
        number_cursor = number;
        copy_uint(number_cursor, number + sizeof(number) - 1,
                  static_cast<unsigned long long>(::time(nullptr)));
        write_all(fd, number, static_cast<std::size_t>(number_cursor - number));
        write_text(fd, ",\n  \"signal\": ");
        number_cursor = number;
        copy_uint(number_cursor, number + sizeof(number) - 1,
                  static_cast<unsigned long long>(signal));
        write_all(fd, number, static_cast<std::size_t>(number_cursor - number));
        write_text(fd, ",\n  \"signal_name\": \"");
        write_text(fd, signal_name(signal));
        write_text(fd, "\",\n  \"frames\": [");

        // backtrace() is provided by glibc/libSystem and only walks the stack
        // into a caller-supplied buffer; with a fixed 64-entry array it cannot
        // allocate. The offline symbolizer needs these raw return addresses:
        // a crash report without frames cannot be diagnosed (DIAG-005 gate).
#ifdef FALCON_HAS_EXECINFO
        void* frames[64] = {};
        const int count = ::backtrace(frames, 64);
        for (int i = 0; i < count; ++i) {
            if (i) write_text(fd, ", ");
            char hex[32] = {};
            char* hex_cursor = hex;
            copy_hex(hex_cursor, hex + sizeof(hex) - 1,
                     reinterpret_cast<unsigned long long>(frames[i]));
            char quoted[40] = {};
            char* cursor = quoted;
            char* end = quoted + sizeof(quoted) - 1;
            copy_literal(cursor, end, "\"");
            const char* hex_end = hex + (hex_cursor - hex);
            for (const char* value = hex; value < hex_end; ++value) {
                if (cursor < end) *cursor++ = *value;
            }
            copy_literal(cursor, end, "\"");
            write_all(fd, quoted, static_cast<std::size_t>(cursor - quoted));
        }
#endif
        write_text(fd, "]\n}\n");
        ::close(fd);
    }
}

void posix_signal_handler(int signal) {
    if (!g_posix_installed || g_reporting.test_and_set()) {
        _exit(128 + signal);
    }
    write_posix_crash_report(signal);
    _exit(128 + signal);
}

bool configure_posix_reporter(const CrashReporterConfig& config, std::string* error) {
    std::error_code ec;
    fs::create_directories(config.report_directory, ec);
    if (ec) {
        if (error) *error = "cannot create crash report directory: " + ec.message();
        return false;
    }
    fs::permissions(config.report_directory, fs::perms::owner_all,
                    fs::perm_options::replace, ec);
    if (ec) {
        if (error) *error = "cannot set crash report directory permissions: " + ec.message();
        return false;
    }

    const std::string directory = config.report_directory.string();
    if (directory.empty() || directory.size() >= kMaxPath) {
        if (error) *error = "crash report directory path is too long";
        return false;
    }
    std::strcpy(g_report_dir, directory.c_str());

    std::size_t copied = 0;
    for (; copied + 1 < kMaxName && copied < config.process_name.size(); ++copied) {
        const char value = config.process_name[copied];
        const bool safe = (value >= 'a' && value <= 'z') ||
                          (value >= 'A' && value <= 'Z') ||
                          (value >= '0' && value <= '9') ||
                          value == '-' || value == '_' || value == '.';
        g_process_name[copied] = safe ? value : '_';
    }
    g_process_name[copied] = '\0';
    if (copied == 0) {
        if (error) *error = "crash reporter process name is empty";
        return false;
    }

    struct sigaction action {};
    action.sa_handler = posix_signal_handler;
    // sigemptyset may be a function-like macro on some platforms (macOS
    // defines it as `(*(set) = 0, 0)`), so it must not be called with a
    // `::` global-scope qualifier — the macro would expand to an
    // expression that cannot follow `::` and fail to compile.
    sigemptyset(&action.sa_mask);
    for (std::size_t i = 0; i < kSignalCount; ++i) {
        if (::sigaction(kSignals[i], &action, &g_previous_actions[i]) != 0) {
            if (error) *error = "cannot install signal handler: " + std::string(std::strerror(errno));
            for (std::size_t j = 0; j < i; ++j) {
                ::sigaction(kSignals[j], &g_previous_actions[j], nullptr);
            }
            return false;
        }
    }
    g_posix_installed = 1;
    return true;
}
#endif

bool is_crash_report(const fs::path& path) {
    const std::string extension = path.extension().string();
    if (extension == ".dmp") return true;
    if (extension != ".json") return false;
    const std::string name = path.filename().string();
    if (name.rfind("stall-", 0) == 0 || name.rfind("exported-", 0) == 0) return false;

    // JSON reports in the diagnostics directory are either stall summaries or
    // POSIX crash reports. Confirm the schema so an unrelated user file is
    // never removed by retention cleanup.
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    char prefix[96] = {};
    input.read(prefix, sizeof(prefix) - 1);
    const std::string head(prefix, static_cast<std::size_t>(input.gcount()));
    return head.find("falcon-posix-crash/1") != std::string::npos;
}

}  // namespace

bool install_crash_reporter(const CrashReporterConfig& config, std::string* error) {
    std::lock_guard<std::mutex> lock(g_mutex);
#ifdef _WIN32
    if (g_installed) return true;
    if (!fs::exists(config.handler_path)) {
        if (error) *error = "crash handler not found: " + config.handler_path.string();
        return false;
    }
    g_config = config;
    g_previous_filter = ::SetUnhandledExceptionFilter(exception_filter);
    g_previous_terminate = std::set_terminate(terminate_handler);
    g_installed = true;
    return true;
#else
    if (g_installed) return true;
    if (!configure_posix_reporter(config, error)) return false;
    g_config = config;
    g_installed = true;
    return true;
#endif
}

void shutdown_crash_reporter() {
    std::lock_guard<std::mutex> lock(g_mutex);
#ifdef _WIN32
    if (!g_installed) return;
    ::SetUnhandledExceptionFilter(g_previous_filter);
    std::set_terminate(g_previous_terminate);
    g_installed = false;
#else
    if (!g_installed) return;
    for (std::size_t i = 0; i < kSignalCount; ++i) {
        ::sigaction(kSignals[i], &g_previous_actions[i], nullptr);
    }
    g_posix_installed = 0;
    g_installed = false;
#endif
}

bool cleanup_crash_reports(const fs::path& directory,
                           int retention_days,
                           int max_total_mb,
                           std::string* error) {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::error_code ec;
    if (!fs::exists(directory, ec)) return true;
    if (!fs::is_directory(directory, ec)) {
        if (error) *error = "crash report path is not a directory: " + directory.string();
        return false;
    }

    using Entry = std::pair<fs::file_time_type, fs::path>;
    std::vector<Entry> entries;
    for (fs::directory_iterator it(directory, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        const fs::path path = it->path();
        if (!is_crash_report(path)) continue;
        const auto modified = it->last_write_time(ec);
        if (ec) continue;
        // time_point::clock works on both libstdc++ (file_clock) and MSVC
        // (filesystem clock alias); filesystem::file_clock is not portable.
        if (retention_days > 0 &&
            modified < decltype(modified)::clock::now() -
                           std::chrono::hours(24 * retention_days)) {
            fs::remove(path, ec);
            if (ec) {
                if (error) *error = "cannot remove stale crash report: " + ec.message();
                return false;
            }
            continue;
        }
        entries.emplace_back(modified, path);
    }

    if (max_total_mb > 0) {
        std::sort(entries.begin(), entries.end(),
                  [](const Entry& left, const Entry& right) {
                      return left.first < right.first;
                  });
        std::uintmax_t total = 0;
        for (const auto& entry : entries) {
            std::error_code size_ec;
            total += fs::file_size(entry.second, size_ec);
            if (size_ec) total = 0;
        }
        const std::uintmax_t limit = static_cast<std::uintmax_t>(max_total_mb) * 1024 * 1024;
        std::size_t index = 0;
        while (total > limit && index < entries.size()) {
            std::error_code size_ec;
            const auto size = fs::file_size(entries[index].second, size_ec);
            if (!size_ec) total -= (size < total) ? size : total;
            fs::remove(entries[index].second, ec);
            if (ec) {
                if (error) *error = "cannot trim crash report: " + ec.message();
                return false;
            }
            ++index;
        }
    }
    return true;
}

#if FALCON_FAILURE_INJECTION
namespace detail {
#if !defined(_WIN32)
void write_posix_crash_report_for_test(int signal) {
    std::lock_guard<std::mutex> lock(g_mutex);
    write_posix_crash_report(signal);
}
#endif
#if defined(_WIN32)
void request_minidump_for_test(bool use_missing_handler) {
    const auto saved = g_config.handler_path;
    if (use_missing_handler) {
        g_config.handler_path = saved.parent_path() / "falcon-missing-handler.exe";
    }
    request_minidump();
    g_config.handler_path = saved;
}
void crash_exception_filter_for_test() {
    // Chain to a real system filter only when an actual exception occurs;
    // pass nullptr pointers with the previous filter temporarily detached.
    // The test hook runs on the test thread while no crash is in flight.
    const auto previous = g_previous_filter;
    g_previous_filter = nullptr;
    (void)exception_filter(nullptr);
    g_previous_filter = previous;
}
#endif
}  // namespace detail
#endif

}  // namespace falcon
