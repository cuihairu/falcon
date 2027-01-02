#pragma once

#include <filesystem>
#include <string>

namespace falcon {

struct CrashReporterConfig {
    std::filesystem::path report_directory;
    std::filesystem::path handler_path;
    std::string process_name;
};

/// Install the platform crash reporter. On Windows this forwards the crashed
/// process to a separate falcon-crash-handler.exe which writes a local
/// minidump. On POSIX the signal handler writes a permission-restricted JSON
/// report with raw stack addresses for offline symbolization. Returns false
/// when the handler is unavailable or setup fails; callers must continue
/// startup regardless.
bool install_crash_reporter(const CrashReporterConfig& config,
                            std::string* error = nullptr);

void shutdown_crash_reporter();

/// Remove crash reports older than retention_days and trim the oldest files
/// until the directory fits max_total_mb. Non-positive limits disable that
/// part of the policy. Returns false when the directory cannot be inspected.
bool cleanup_crash_reports(const std::filesystem::path& directory,
                           int retention_days,
                           int max_total_mb,
                           std::string* error = nullptr);

#if FALCON_FAILURE_INJECTION
/// Test-only crash-path entry points. They exercise the minidump / POSIX
/// report serialization paths without terminating the calling process.
/// Compiled only when failure injection is enabled (test builds).
namespace detail {
#if defined(_WIN32)
void request_minidump_for_test(bool use_missing_handler = false);
void crash_exception_filter_for_test();
#else
void write_posix_crash_report_for_test(int signal);
#endif
}  // namespace detail
#endif

}  // namespace falcon
