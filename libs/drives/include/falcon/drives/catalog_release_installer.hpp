/**
 * @file catalog_release_installer.hpp
 * @brief PLUGCAT-003 independent updater for signed catalog releases
 *
 * Verifies a user-confirmed release against a freshly re-verified signed
 * catalog and trust root, downloads the artifact into a quarantine, checks
 * SHA-256, length, ABI, platform, license and permissions, then atomically
 * promotes it into the live plugin directory. Any change to the confirmed
 * catalog, release version or artifact digest forces a new confirmation.
 * Failures leave the active version untouched and never execute plugin code.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <falcon/drives/remote_catalog_browser.hpp>

namespace falcon::drives {

enum class CatalogInstallStatus {
    Ok,
    ConfirmationRequired,
    ConfirmationChanged,
    CatalogRejected,
    ReleaseNotFound,
    IncompatibleRelease,
    DownloadFailed,
    DigestMismatch,
    LengthMismatch,
    StageFailed,
    LifecycleDenied,
};

std::string catalog_install_status_name(CatalogInstallStatus status);

struct CatalogInstallConfirmation {
    std::string confirmation_id;
    std::string catalog_url;
    std::string catalog_id;
    std::string release_id;
    std::string plugin_id;
    std::string version;
    std::string artifact_url;
    std::string artifact_sha256;
    std::uint64_t artifact_length = 0u;
    std::vector<std::string> permissions;
};

struct CatalogInstallOutcome {
    CatalogInstallStatus status = CatalogInstallStatus::ConfirmationRequired;
    std::string reason_code;
    std::string message;
    std::string staged_path;
    std::string live_path;
    std::string active_version;
    std::string diagnostic_path;
    bool restart_required = true;
};

/// Download callback: returns false on failure; sets body or error text.
using CatalogFetchFn = RemoteCatalogBrowser::FetchFn;

class CatalogReleaseInstaller {
public:
    CatalogReleaseInstaller(RemoteCatalogBrowser browser,
                            CatalogFetchFn artifact_fetch,
                            std::string plugins_dir,
                            std::string quarantine_dir,
                            std::string now_iso = {},
                            std::string falcon_version = {});

    /// Persist an explicit user confirmation for one verified release view.
    bool confirm(const CatalogInstallConfirmation& confirmation,
                 std::string& error);
    [[nodiscard]] std::vector<CatalogInstallConfirmation> confirmations() const;

    /// Re-verify catalog and confirmation, download to quarantine, verify all
    /// gates and atomically promote. Zero side effects on every rejection.
    CatalogInstallOutcome install(const std::string& confirmation_id);

    /// Read back the active installed version via an injected loader probe
    /// and return the last diagnostic for that plugin, if any.
    bool readback_active_version(
        const std::string& plugin_id,
        const std::function<bool(const std::string& version, std::string& error)>& probe,
        std::string& version,
        std::string& diagnostic);

    [[nodiscard]] std::string diagnostic_path() const noexcept {
        return diagnostic_path_;
    }

private:
    CatalogInstallOutcome fail(CatalogInstallStatus status,
                               const std::string& code,
                               const std::string& message,
                               const std::string& plugin_id = {}) const;

    RemoteCatalogBrowser browser_;
    CatalogFetchFn artifact_fetch_;
    std::string plugins_dir_;
    std::string quarantine_dir_;
    std::string now_iso_;
    std::string falcon_version_;
    std::string confirmations_path_;
    std::string diagnostic_path_;
};

/// Serialize/deserialize a confirmation document for CLI handoff.
std::string serialize_confirmation(const CatalogInstallConfirmation& c);
bool parse_confirmation(const std::string& json_text,
                        CatalogInstallConfirmation& out,
                        std::string& error);

} // namespace falcon::drives
