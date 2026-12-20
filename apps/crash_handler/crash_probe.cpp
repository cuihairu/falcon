// Test-only child process: installs the local crash reporter and aborts so a
// parent test can verify that a readable minidump was written offline.

#include <falcon/crash_reporter.hpp>

#include <cstdlib>
#include <filesystem>
#include <string>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

int main(int argc, char** argv) {
    falcon::CrashReporterConfig config;
    config.process_name = "falcon-crash-probe";
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--dir" && i + 1 < argc) config.report_directory = argv[++i];
        else if (arg == "--handler" && i + 1 < argc) config.handler_path = argv[++i];
        else if (arg == "--process" && i + 1 < argc) config.process_name = argv[++i];
    }
    falcon::install_crash_reporter(config);
#ifdef _WIN32
    ::SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    // std::abort() uses fail-fast and does not reach SetUnhandledExceptionFilter.
    // Raise a real SEH exception so the local reporter can produce a dump.
    ::RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
#endif
    std::abort();
}
