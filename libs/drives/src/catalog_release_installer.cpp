/**
 * @file catalog_release_installer.cpp
 * @brief PLUGCAT-003 independent updater for signed catalog releases
 */

#include "falcon/drives/catalog_release_installer.hpp"

#include <falcon/drives/market_manifest.hpp>
#include <falcon/drives/plugin_lifecycle_guard.hpp>

#include <nlohmann/json.hpp>
#include <openssl/sha.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace falcon::drives {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

std::string sha256_bytes(const std::string& bytes) {
    unsigned char digest[SHA256_DIGEST_LENGTH] = {};
    SHA256(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), digest);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(sizeof(digest) * 2u);
    for (unsigned char b : digest) {
        out.push_back(kHex[(b >> 4) & 0xFu]);
        out.push_back(kHex[b & 0xFu]);
    }
    return out;
}

std::string read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool write_text_atomic(const fs::path& path, const std::string& text) {
    const fs::path tmp = path.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << text;
        out.flush();
        if (!out.good()) return false;
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

std::string safe_plugin_filename(const std::string& plugin_id) {
    std::string out;
    out.reserve(plugin_id.size() + 8u);
    for (char c : plugin_id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        out.push_back(ok ? c : '_');
    }
    return out;
}

std::string active_version_path(const fs::path& plugins_dir,
                                const std::string& plugin_id) {
    return (plugins_dir / (safe_plugin_filename(plugin_id) + ".active.json")).string();
}

bool load_active_version(const std::string& path, std::string& version,
                         std::string& sha256) {
    Json doc = Json::parse(read_text(path), nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) return false;
    if (!doc.contains("version") || !doc["version"].is_string() ||
        !doc.contains("sha256") || !doc["sha256"].is_string()) return false;
    version = doc["version"].get<std::string>();
    sha256 = doc["sha256"].get<std::string>();
    return true;
}

bool same_permissions(const std::vector<std::string>& a,
                      const std::vector<std::string>& b) {
    std::vector<std::string> sa = a;
    std::vector<std::string> sb = b;
    std::sort(sa.begin(), sa.end());
    std::sort(sb.begin(), sb.end());
    return sa == sb;
}

Json to_json(const CatalogInstallConfirmation& c) {
    Json doc;
    doc["confirmation_id"] = c.confirmation_id;
    doc["catalog_url"] = c.catalog_url;
    doc["catalog_id"] = c.catalog_id;
    doc["release_id"] = c.release_id;
    doc["plugin_id"] = c.plugin_id;
    doc["version"] = c.version;
    doc["artifact_url"] = c.artifact_url;
    doc["artifact_sha256"] = c.artifact_sha256;
    doc["artifact_length"] = c.artifact_length;
    doc["permissions"] = c.permissions;
    return doc;
}

bool confirmation_from_json(const Json& doc,
                            CatalogInstallConfirmation& out,
                            std::string& error) {
    if (!doc.is_object()) { error = "invalid_confirmation"; return false; }
    const std::vector<const char*> required = {
        "confirmation_id", "catalog_url", "catalog_id", "release_id",
        "plugin_id", "version", "artifact_url", "artifact_sha256",
        "artifact_length", "permissions",
    };
    for (const char* key : required) {
        if (!doc.contains(key)) { error = "missing_confirmation_field"; return false; }
    }
    if (!doc["confirmation_id"].is_string() || doc["confirmation_id"].get<std::string>().empty() ||
        !doc["catalog_url"].is_string() || !doc["catalog_id"].is_string() ||
        !doc["release_id"].is_string() || !doc["plugin_id"].is_string() ||
        !doc["version"].is_string() || !doc["artifact_url"].is_string() ||
        !doc["artifact_sha256"].is_string() ||
        !doc["artifact_length"].is_number_unsigned() || !doc["permissions"].is_array()) {
        error = "invalid_confirmation_field";
        return false;
    }
    std::vector<std::string> perms;
    for (const auto& p : doc["permissions"]) {
        if (!p.is_string()) { error = "invalid_confirmation_field"; return false; }
        perms.push_back(p.get<std::string>());
    }
    out = CatalogInstallConfirmation{
        doc["confirmation_id"].get<std::string>(),
        doc["catalog_url"].get<std::string>(),
        doc["catalog_id"].get<std::string>(),
        doc["release_id"].get<std::string>(),
        doc["plugin_id"].get<std::string>(),
        doc["version"].get<std::string>(),
        doc["artifact_url"].get<std::string>(),
        doc["artifact_sha256"].get<std::string>(),
        doc["artifact_length"].get<std::uint64_t>(),
        std::move(perms),
    };
    error.clear();
    return true;
}

std::string default_falcon_version() {
#ifdef FALCON_VERSION_STRING
    return FALCON_VERSION_STRING;
#else
    return "0.1.0";
#endif
}

} // namespace

std::string catalog_install_status_name(CatalogInstallStatus status) {
    switch (status) {
        case CatalogInstallStatus::Ok: return "ok";
        case CatalogInstallStatus::ConfirmationRequired: return "confirmation_required";
        case CatalogInstallStatus::ConfirmationChanged: return "confirmation_changed";
        case CatalogInstallStatus::CatalogRejected: return "catalog_rejected";
        case CatalogInstallStatus::ReleaseNotFound: return "release_not_found";
        case CatalogInstallStatus::IncompatibleRelease: return "incompatible_release";
        case CatalogInstallStatus::DownloadFailed: return "download_failed";
        case CatalogInstallStatus::DigestMismatch: return "digest_mismatch";
        case CatalogInstallStatus::LengthMismatch: return "length_mismatch";
        case CatalogInstallStatus::StageFailed: return "stage_failed";
        case CatalogInstallStatus::LifecycleDenied: return "lifecycle_denied";
    }
    return "unknown";
}

std::string serialize_confirmation(const CatalogInstallConfirmation& c) {
    return to_json(c).dump(2);
}

bool parse_confirmation(const std::string& json_text,
                        CatalogInstallConfirmation& out,
                        std::string& error) {
    Json doc = Json::parse(json_text, nullptr, false);
    if (doc.is_discarded()) { error = "invalid_json"; return false; }
    return confirmation_from_json(doc, out, error);
}

CatalogReleaseInstaller::CatalogReleaseInstaller(
    RemoteCatalogBrowser browser,
    CatalogFetchFn artifact_fetch,
    std::string plugins_dir,
    std::string quarantine_dir,
    std::string now_iso,
    std::string falcon_version)
    : browser_(std::move(browser)),
      artifact_fetch_(std::move(artifact_fetch)),
      plugins_dir_(std::move(plugins_dir)),
      quarantine_dir_(std::move(quarantine_dir)),
      now_iso_(std::move(now_iso)),
      falcon_version_(falcon_version.empty() ? default_falcon_version()
                                             : std::move(falcon_version)),
      confirmations_path_((fs::path(quarantine_dir_) / "catalog-confirmations.json").string()),
      diagnostic_path_((fs::path(quarantine_dir_) / "install-diagnostics.jsonl").string())
{
    std::error_code ec;
    fs::create_directories(plugins_dir_, ec);
    fs::create_directories(quarantine_dir_, ec);
    std::string ignored;
    browser_.load(ignored);
}

bool CatalogReleaseInstaller::confirm(const CatalogInstallConfirmation& confirmation,
                                      std::string& error) {
    if (confirmation.confirmation_id.empty() || confirmation.catalog_url.empty() ||
        confirmation.release_id.empty() || confirmation.plugin_id.empty() ||
        confirmation.version.empty() || confirmation.catalog_id.empty() ||
        confirmation.artifact_url.empty() ||
        confirmation.artifact_sha256.size() != 64u || confirmation.artifact_length == 0u) {
        error = "invalid_confirmation";
        return false;
    }
    if (browser_.trust_roots().empty()) {
        error = "no_trust_root";
        return false;
    }
    std::vector<CatalogInstallConfirmation> list = confirmations();
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&](const CatalogInstallConfirmation& c) {
                                  return c.confirmation_id == confirmation.confirmation_id;
                              }),
               list.end());
    list.push_back(confirmation);
    Json doc;
    doc["schema_version"] = 1;
    doc["confirmations"] = Json::array();
    for (const auto& item : list) doc["confirmations"].push_back(to_json(item));
    if (!write_text_atomic(confirmations_path_, doc.dump(2))) {
        error = "confirmation_store_write_failed";
        return false;
    }
    error.clear();
    return true;
}

std::vector<CatalogInstallConfirmation> CatalogReleaseInstaller::confirmations() const {
    Json doc = Json::parse(read_text(confirmations_path_), nullptr, false);
    if (doc.is_discarded() || !doc.is_object() || !doc.contains("confirmations") ||
        !doc["confirmations"].is_array()) return {};
    std::vector<CatalogInstallConfirmation> out;
    for (const auto& item : doc["confirmations"]) {
        CatalogInstallConfirmation c;
        std::string ignored;
        if (confirmation_from_json(item, c, ignored)) out.push_back(std::move(c));
    }
    return out;
}

CatalogInstallOutcome CatalogReleaseInstaller::fail(
    CatalogInstallStatus status,
    const std::string& code,
    const std::string& message,
    const std::string& plugin_id) const
{
    CatalogInstallOutcome out;
    out.status = status;
    out.reason_code = code;
    out.message = message;
    out.diagnostic_path = diagnostic_path_;
    {
        std::ofstream log(diagnostic_path_, std::ios::app);
        if (log) {
            Json rec;
            rec["at"] = now_iso_;
            rec["plugin_id"] = plugin_id;
            rec["status"] = catalog_install_status_name(status);
            rec["reason_code"] = code;
            rec["message"] = message;
            log << rec.dump() << "\n";
        }
    }
    return out;
}

CatalogInstallOutcome CatalogReleaseInstaller::install(
    const std::string& confirmation_id)
{
    CatalogInstallConfirmation confirmed;
    bool found = false;
    for (const auto& item : confirmations()) {
        if (item.confirmation_id == confirmation_id) {
            confirmed = item;
            found = true;
            break;
        }
    }
    if (!found) {
        return fail(CatalogInstallStatus::ConfirmationRequired,
                    "confirmation_required", "no persisted user confirmation for this release");
    }

    const CatalogBrowseResult browse =
        browser_.browse(confirmed.catalog_url, current_catalog_platform(), falcon_version_, 1u);
    if (!browse.install_allowed()) {
        return fail(CatalogInstallStatus::CatalogRejected,
                    browse.reason_code,
                    "catalog rejected: " + browse.message,
                    confirmed.plugin_id);
    }
    const CatalogReleaseView* release = nullptr;
    for (const auto& r : browse.releases) {
        if (r.release_id == confirmed.release_id) { release = &r; break; }
    }
    if (release == nullptr) {
        return fail(CatalogInstallStatus::ReleaseNotFound,
                    "release_not_found", "confirmed release is missing from the catalog",
                    confirmed.plugin_id);
    }
    if (browse.catalog_id != confirmed.catalog_id ||
        release->plugin_id != confirmed.plugin_id ||
        release->version != confirmed.version ||
        release->artifact_sha256 != confirmed.artifact_sha256 ||
        release->artifact_length != confirmed.artifact_length ||
        release->artifact_url != confirmed.artifact_url ||
        !same_permissions(release->permissions, confirmed.permissions)) {
        return fail(CatalogInstallStatus::ConfirmationChanged,
                    "confirmation_changed",
                    "catalog, version, artifact digest or permissions changed since confirmation",
                    confirmed.plugin_id);
    }
    if (!release->compatible || release->plugin_type != "drive" ||
        release->license.empty() || release->abi_version != 1u) {
        return fail(CatalogInstallStatus::IncompatibleRelease,
                    release->compatibility_reason.empty()
                        ? "incompatible_release" : release->compatibility_reason,
                    "release is not a compatible drives plugin",
                    confirmed.plugin_id);
    }

    std::string payload;
    std::string fetch_error;
    if (!artifact_fetch_ || !artifact_fetch_(release->artifact_url, payload, fetch_error)) {
        return fail(CatalogInstallStatus::DownloadFailed,
                    "artifact_download_failed",
                    fetch_error.empty() ? "artifact fetch failed" : fetch_error,
                    confirmed.plugin_id);
    }
    if (payload.size() != release->artifact_length ||
        payload.size() != confirmed.artifact_length) {
        return fail(CatalogInstallStatus::LengthMismatch,
                    "artifact_length_mismatch",
                    "downloaded artifact length differs from signed length",
                    confirmed.plugin_id);
    }
    const std::string actual_sha = sha256_bytes(payload);
    if (actual_sha != release->artifact_sha256 || actual_sha != confirmed.artifact_sha256) {
        return fail(CatalogInstallStatus::DigestMismatch,
                    "artifact_sha256_mismatch",
                    "downloaded artifact SHA-256 differs from signed digest",
                    confirmed.plugin_id);
    }

    const std::string stem = safe_plugin_filename(confirmed.plugin_id);
    const fs::path quarantine_payload =
        fs::path(quarantine_dir_) / (stem + "-" + confirmed.version + ".payload");
    const fs::path tmp_payload = quarantine_payload.string() + ".tmp";
    {
        std::ofstream out(tmp_payload, std::ios::binary | std::ios::trunc);
        if (!out) {
            return fail(CatalogInstallStatus::StageFailed, "quarantine_write_failed",
                        "cannot write artifact into quarantine", confirmed.plugin_id);
        }
        out << payload;
        out.flush();
        if (!out.good()) {
            std::error_code ec;
            fs::remove(tmp_payload, ec);
            return fail(CatalogInstallStatus::StageFailed, "quarantine_write_failed",
                        "quarantine write failed", confirmed.plugin_id);
        }
    }
    if (sha256_file(tmp_payload.string()) != actual_sha) {
        std::error_code ec;
        fs::remove(tmp_payload, ec);
        return fail(CatalogInstallStatus::StageFailed, "quarantine_integrity_failed",
                    "quarantined payload failed integrity check", confirmed.plugin_id);
    }

    const std::string active_path = active_version_path(fs::path(plugins_dir_), confirmed.plugin_id);
    std::string old_version;
    std::string old_sha;
    const bool had_active = load_active_version(active_path, old_version, old_sha);
    const fs::path live_payload = fs::path(plugins_dir_) / (stem + ".plugin");
    const fs::path backup_payload = fs::path(quarantine_dir_) / (stem + ".previous.plugin");
    const std::string backup_version = active_path + ".previous";

    PluginLifecycleGuard lifecycle{fs::path(quarantine_dir_)};
    if (had_active) {
        PluginSlot existing_slot;
        if (!lifecycle.get_slot(confirmed.plugin_id, existing_slot)) {
            std::string reg_error;
            if (!lifecycle.register_plugin(PluginVersion{confirmed.plugin_id, old_version,
                                                          old_sha, live_payload.string(), {}},
                                           reg_error)) {
                std::error_code ec;
                fs::remove(tmp_payload, ec);
                return fail(CatalogInstallStatus::LifecycleDenied, "lifecycle_register_failed",
                            reg_error, confirmed.plugin_id);
            }
        }
        const bool same_verified_version =
            old_version == confirmed.version && old_sha == actual_sha;
        if (!same_verified_version) {
            const auto decision = lifecycle.update(
                PluginVersion{confirmed.plugin_id, confirmed.version, actual_sha,
                              tmp_payload.string(), {}},
                PluginDependencies{}, DependencyPolicy::RequireRestart);
            if (!decision.allowed || !decision.requires_restart) {
                std::error_code ec;
                fs::remove(tmp_payload, ec);
                return fail(CatalogInstallStatus::LifecycleDenied,
                            decision.reason_code.empty() ? "lifecycle_denied" : decision.reason_code,
                            "lifecycle guard refused staged update", confirmed.plugin_id);
            }
        }
    }

    std::error_code ec;
    fs::rename(tmp_payload, quarantine_payload, ec);
    if (ec) {
        fs::remove(tmp_payload, ec);
        return fail(CatalogInstallStatus::StageFailed, "quarantine_promote_failed",
                    ec.message(), confirmed.plugin_id);
    }

    bool had_live_backup = false;
    if (fs::exists(live_payload, ec)) {
        fs::rename(live_payload, backup_payload, ec);
        if (ec) {
            fs::remove(quarantine_payload, ec);
            return fail(CatalogInstallStatus::StageFailed, "active_backup_failed",
                        ec.message(), confirmed.plugin_id);
        }
        had_live_backup = true;
    }
    if (had_active) {
        fs::copy_file(active_path, backup_version,
                      fs::copy_options::overwrite_existing, ec);
    }
    fs::rename(quarantine_payload, live_payload, ec);
    if (ec) {
        if (had_live_backup) fs::rename(backup_payload, live_payload, ec);
        return fail(CatalogInstallStatus::StageFailed, "atomic_promote_failed",
                    ec.message(), confirmed.plugin_id);
    }
    Json active;
    active["plugin_id"] = confirmed.plugin_id;
    active["version"] = confirmed.version;
    active["release_id"] = confirmed.release_id;
    active["catalog_id"] = confirmed.catalog_id;
    active["sha256"] = actual_sha;
    active["payload"] = live_payload.string();
    active["restart_required"] = release->restart_required;
    if (!write_text_atomic(active_path, active.dump(2))) {
        if (had_live_backup) {
            std::error_code rollback_ec;
            fs::remove(live_payload, rollback_ec);
            fs::rename(backup_payload, live_payload, rollback_ec);
        }
        if (had_active) fs::rename(backup_version, active_path, ec);
        return fail(CatalogInstallStatus::StageFailed, "active_record_write_failed",
                    "failed to persist active version record; rolled back",
                    confirmed.plugin_id);
    }
    if (!had_active) {
        std::string reg_error;
        lifecycle.register_plugin(PluginVersion{confirmed.plugin_id, confirmed.version,
                                                actual_sha, live_payload.string(), {}},
                                  reg_error);
    }

    CatalogInstallOutcome out;
    out.status = CatalogInstallStatus::Ok;
    out.reason_code = "ok";
    out.message = "verified release staged and promoted; restart required to load";
    out.staged_path = quarantine_payload.string();
    out.live_path = live_payload.string();
    out.active_version = confirmed.version;
    out.diagnostic_path = diagnostic_path_;
    out.restart_required = release->restart_required;
    return out;
}

bool CatalogReleaseInstaller::readback_active_version(
    const std::string& plugin_id,
    const std::function<bool(const std::string& version, std::string& error)>& probe,
    std::string& version,
    std::string& diagnostic)
{
    std::string sha;
    if (!load_active_version(active_version_path(fs::path(plugins_dir_), plugin_id),
                             version, sha)) {
        diagnostic = "active_version_record_missing";
        return false;
    }
    const fs::path payload = fs::path(plugins_dir_) /
                             (safe_plugin_filename(plugin_id) + ".plugin");
    if (!fs::exists(payload) || sha256_file(payload.string()) != sha) {
        diagnostic = "active_payload_digest_mismatch";
        return false;
    }
    if (probe) {
        std::string probe_error;
        if (!probe(version, probe_error)) {
            diagnostic = probe_error.empty() ? "loader_version_mismatch" : probe_error;
            return false;
        }
    }
    diagnostic.clear();
    return true;
}

} // namespace falcon::drives
