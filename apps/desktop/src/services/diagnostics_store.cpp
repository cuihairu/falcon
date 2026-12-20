#include "diagnostics_store.hpp"

#include <QSettings>
#include <QStandardPaths>
#include <QString>
#include <QUuid>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <random>
#include <regex>
#include <sstream>
#include <utility>

namespace falcon::desktop {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::system_clock;

std::string json_escape(const std::string& value) {
    std::ostringstream out;
    for (const char c : value) {
        switch (c) {
        case '"': out << "\\\""; break;
        case '\\': out << "\\\\"; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default: out << c; break;
        }
    }
    return out.str();
}

std::string json_unescape(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (value[i] != '\\' || i + 1 >= value.size()) {
            out.push_back(value[i]);
            continue;
        }
        const char next = value[++i];
        switch (next) {
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        default: out.push_back(next); break;
        }
    }
    return out;
}

std::string json_field(const std::string& text, const std::string& key) {
    // Hand-rolled parser: std::regex blows its stack on oversized summaries.
    const std::string needle = "\"" + key + "\"";
    const auto key_pos = text.find(needle);
    if (key_pos == std::string::npos) return {};
    const auto colon = text.find(':', key_pos + needle.size());
    if (colon == std::string::npos) return {};
    const auto quote = text.find('"', colon + 1);
    if (quote == std::string::npos) return {};

    std::string out;
    bool escaped = false;
    for (std::size_t i = quote + 1; i < text.size(); ++i) {
        const char c = text[i];
        if (escaped) {
            switch (c) {
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            default: out.push_back(c); break;
            }
            escaped = false;
            continue;
        }
        if (c == '\\') {
            escaped = true;
            continue;
        }
        if (c == '"') break;
        out.push_back(c);
    }
    return out;
}

std::string timestamp(const Clock::time_point& when, const char* format) {
    const auto seconds = Clock::to_time_t(when);
    std::tm local{};
#ifdef _WIN32
    ::localtime_s(&local, &seconds);
#else
    ::localtime_r(&seconds, &local);
#endif
    std::ostringstream out;
    out << std::put_time(&local, format);
    return out.str();
}

std::uintmax_t file_bytes(const fs::path& path) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    return ec ? 0 : size;
}

}  // namespace

DiagnosticsPolicy DiagnosticsPolicy::from_settings() {
    QSettings settings;
    settings.beginGroup(QStringLiteral("desktop"));
    settings.beginGroup(QStringLiteral("diagnostics"));

    DiagnosticsPolicy policy;
    policy.crash_collection_enabled =
        settings.value(QStringLiteral("crash_collection_enabled"), true).toBool();
    policy.stall_monitoring_enabled =
        settings.value(QStringLiteral("stall_monitoring_enabled"), true).toBool();
    policy.auto_send_summary_enabled =
        settings.value(QStringLiteral("auto_send_summary_enabled"), false).toBool();
    policy.retention_days = std::clamp(
        settings.value(QStringLiteral("retention_days"), 30).toInt(), 0, 365);
    policy.max_total_mb = std::clamp(
        settings.value(QStringLiteral("max_total_mb"), 100).toInt(), 1, 1024);
    policy.upload_endpoint =
        settings.value(QStringLiteral("upload_endpoint"),
                       QStringLiteral("http://127.0.0.1:8790")).toString();
    policy.install_id = settings.value(QStringLiteral("install_id")).toString();
    if (policy.install_id.isEmpty()) {
        policy.install_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        settings.setValue(QStringLiteral("install_id"), policy.install_id);
    }
    return policy;
}

void DiagnosticsPolicy::to_settings() const {
    QSettings settings;
    settings.beginGroup(QStringLiteral("desktop"));
    settings.beginGroup(QStringLiteral("diagnostics"));
    settings.setValue(QStringLiteral("crash_collection_enabled"), crash_collection_enabled);
    settings.setValue(QStringLiteral("stall_monitoring_enabled"), stall_monitoring_enabled);
    settings.setValue(QStringLiteral("auto_send_summary_enabled"), auto_send_summary_enabled);
    settings.setValue(QStringLiteral("retention_days"), retention_days);
    settings.setValue(QStringLiteral("max_total_mb"), max_total_mb);
    settings.setValue(QStringLiteral("upload_endpoint"), upload_endpoint);
    settings.setValue(QStringLiteral("install_id"), install_id);
}

fs::path DiagnosticsPolicy::default_directory() {
    return fs::path(QStandardPaths::writableLocation(
                        QStandardPaths::AppLocalDataLocation).toStdString()) /
           "diagnostics";
}

DiagnosticReport DiagnosticsStore::parse_report(const fs::path& path) {
    DiagnosticReport report;
    std::ifstream input(path);
    std::ostringstream body;
    body << input.rdbuf();
    const std::string text = body.str();

    report.path = path;
    report.id = json_field(text, "id");
    report.kind = json_field(text, "kind");
    report.created_at = json_field(text, "created_at");
    report.summary = json_field(text, "summary");
    report.bytes = file_bytes(path);
    report.has_raw = !report.id.empty() && fs::exists(raw_path(path.parent_path(), report.id));
    return report;
}

std::string DiagnosticsStore::make_id() {
    static std::random_device random;
    const auto now = Clock::now();
    std::ostringstream out;
    out << "stall-" << timestamp(now, "%Y%m%d-%H%M%S") << "-"
        << std::hex << random();
    return out.str();
}

fs::path DiagnosticsStore::raw_path(const fs::path& dir, const std::string& id) {
    return dir / (id + ".dmp");
}

std::vector<DiagnosticReport> DiagnosticsStore::list(const fs::path& dir) {
    std::vector<DiagnosticReport> reports;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return reports;

    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file() || it->path().extension() != ".json") continue;
        const std::string filename = it->path().filename().string();
        if (filename.rfind("stall-", 0) != 0) continue;
        auto report = parse_report(it->path());
        if (!report.id.empty()) reports.push_back(std::move(report));
    }
    std::sort(reports.begin(), reports.end(),
              [](const DiagnosticReport& a, const DiagnosticReport& b) {
                  return a.created_at > b.created_at;
              });
    return reports;
}

std::string DiagnosticsStore::append_stall_report(
    const fs::path& dir,
    const DiagnosticsPolicy& policy,
    const std::string& summary,
    const std::vector<std::string>& frames) {
    if (!policy.stall_monitoring_enabled) return {};

    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) return {};

    const auto now = Clock::now();
    const std::string id = make_id();
    const fs::path path = dir / (id + ".json");
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) return {};

    output << "{\n"
           << "  \"id\": \"" << json_escape(id) << "\",\n"
           << "  \"kind\": \"stall\",\n"
           << "  \"created_at\": \"" << timestamp(now, "%Y-%m-%dT%H:%M:%S") << "\",\n"
           << "  \"summary\": \"" << json_escape(summary) << "\",\n"
           << "  \"frames\": [";
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (i) output << ", ";
        output << '"' << json_escape(frames[i]) << '"';
    }
    output << "]\n}\n";
    output.close();

    apply_retention(dir, policy);
    return id;
}

void DiagnosticsStore::apply_retention(const fs::path& dir,
                                       const DiagnosticsPolicy& policy) {
    auto reports = list(dir);
    std::vector<std::pair<fs::file_time_type, DiagnosticReport>> entries;
    for (auto& report : reports) {
        std::error_code ec;
        entries.emplace_back(fs::last_write_time(report.path, ec), report);
    }
    std::sort(entries.begin(), entries.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    const auto now = fs::file_time_type::clock::now();
    if (policy.retention_days > 0) {
        const auto cutoff = now - std::chrono::hours(24 * policy.retention_days);
        for (auto it = entries.begin(); it != entries.end();) {
            if (it->first < cutoff) {
                fs::remove(it->second.path);
                fs::remove(raw_path(dir, it->second.id));
                it = entries.erase(it);
            } else {
                ++it;
            }
        }
    }

    if (policy.max_total_mb <= 0) return;
    const std::uintmax_t limit =
        static_cast<std::uintmax_t>(policy.max_total_mb) * 1024u * 1024u;
    std::uintmax_t total = 0;
    for (const auto& entry : entries) total += file_bytes(entry.second.path);

    for (auto it = entries.begin(); it != entries.end() && total > limit;) {
        total -= std::min(total, file_bytes(it->second.path));
        fs::remove(it->second.path);
        fs::remove(raw_path(dir, it->second.id));
        it = entries.erase(it);
    }
}

bool DiagnosticsStore::remove_report(const fs::path& dir, const std::string& id) {
    for (const auto& report : list(dir)) {
        if (report.id != id) continue;
        std::error_code ec;
        fs::remove(report.path, ec);
        fs::remove(raw_path(dir, id), ec);
        return true;
    }
    return false;
}

void DiagnosticsStore::clear_reports(const fs::path& dir) {
    for (const auto& report : list(dir)) {
        std::error_code ec;
        fs::remove(report.path, ec);
        fs::remove(raw_path(dir, report.id), ec);
    }
}

bool DiagnosticsStore::export_report(const fs::path& dir,
                                     const std::string& id,
                                     const fs::path& target,
                                     bool include_raw,
                                     std::string& error) {
    for (const auto& report : list(dir)) {
        if (report.id != id) continue;
        std::error_code ec;
        if (target.has_parent_path()) fs::create_directories(target.parent_path(), ec);
        fs::copy_file(report.path, target, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            error = ec.message();
            return false;
        }
        if (include_raw) {
            const auto raw = raw_path(dir, id);
            if (fs::exists(raw)) {
                auto dump_target = target;
                dump_target.replace_extension(".dmp");
                fs::copy_file(raw, dump_target,
                              fs::copy_options::overwrite_existing, ec);
                if (ec) {
                    error = ec.message();
                    return false;
                }
            }
        }
        return true;
    }
    error = "diagnostic report not found";
    return false;
}

}  // namespace falcon::desktop
