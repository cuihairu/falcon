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
/// minidump. Returns false when the handler is unavailable or the platform
/// has no implementation; callers must continue startup regardless.
bool install_crash_reporter(const CrashReporterConfig& config,
                            std::string* error = nullptr);

void shutdown_crash_reporter();

}  // namespace falcon
