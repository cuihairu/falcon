#pragma once

#include <QString>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace falcon::desktop {

/// Diagnostics policy. Upload is opt-in only: auto_send_summary_enabled
/// defaults to false and the endpoint/install id are persisted separately so
/// a user can review and revoke the authorization at any time.
struct DiagnosticsPolicy {
    bool crash_collection_enabled = true;
    bool stall_monitoring_enabled = true;
    bool auto_send_summary_enabled = false;
    int retention_days = 30;
    int max_total_mb = 100;
    QString upload_endpoint = QStringLiteral("http://127.0.0.1:8790");
    QString install_id;

    static DiagnosticsPolicy from_settings();
    void to_settings() const;

    static std::filesystem::path default_directory();
};

struct DiagnosticReport {
    std::string id;
    std::string kind;
    std::string created_at;
    std::string summary;
    std::uintmax_t bytes = 0;
    bool has_raw = false;
    std::filesystem::path path;
};

/// Local report inbox. Reports are JSON summaries plus optional raw dumps;
/// all operations are filesystem-only and work offline.
class DiagnosticsStore {
public:
    static std::vector<DiagnosticReport> list(const std::filesystem::path& dir);

    /// Returns the new report id, or an empty string when local collection is
    /// disabled by policy.
    static std::string append_stall_report(
        const std::filesystem::path& dir,
        const DiagnosticsPolicy& policy,
        const std::string& summary,
        const std::vector<std::string>& frames = {});

    static void apply_retention(const std::filesystem::path& dir,
                                const DiagnosticsPolicy& policy);
    static bool remove_report(const std::filesystem::path& dir,
                              const std::string& id);
    static void clear_reports(const std::filesystem::path& dir);

    /// Copy the summary to `target`; with include_raw, also copy the raw dump
    /// to `target` with a .dmp suffix when one exists.
    static bool export_report(const std::filesystem::path& dir,
                              const std::string& id,
                              const std::filesystem::path& target,
                              bool include_raw,
                              std::string& error);

    static std::filesystem::path raw_path(const std::filesystem::path& dir,
                                          const std::string& id);

private:
    static std::string make_id();
    static DiagnosticReport parse_report(const std::filesystem::path& path);
};

}  // namespace falcon::desktop
