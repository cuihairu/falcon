#include <falcon/crash_reporter.hpp>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <mutex>
#include <sstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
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
#endif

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
    (void)config;
    if (error) *error = "crash reporter is Windows-only in this build";
    return false;
#endif
}

void shutdown_crash_reporter() {
    std::lock_guard<std::mutex> lock(g_mutex);
#ifdef _WIN32
    if (!g_installed) return;
    ::SetUnhandledExceptionFilter(g_previous_filter);
    std::set_terminate(g_previous_terminate);
    g_installed = false;
#endif
}

}  // namespace falcon
