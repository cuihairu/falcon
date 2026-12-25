/**
 * @file market_install_service.hpp
 * @brief Desktop-side wrapper over the signed market stack (PLUGIN-MARKET-001)
 *
 * Thin seam between the plugin market page and the drives market library:
 * verifies a signed index and installs every listed plugin, asking the
 * caller's gate per plugin. The page turns the gate into the permission
 * dialog; the service itself is Qt-free so it can be tested headless.
 *
 * Scope: local index files only. Remote index installs stay with the
 * standalone falcon-market-updater binary, which owns the curl fetch.
 */

#pragma once

#include <falcon/drives/market_updater.hpp>

#include <functional>
#include <string>
#include <vector>

namespace falcon::desktop {

struct MarketInstallOutcome {
    bool index_verified = false;
    /// ManifestStatus name as a plain string ("ok", "bad-signature", ...).
    std::string status;
    std::vector<std::string> installed_paths;
    /// One line per plugin that was denied or could not be installed.
    std::vector<std::string> failures;
};

class MarketInstallService {
public:
    /// Returning false denies just that plugin; the run continues with the
    /// remaining entries. Receives the verified publisher identity.
    using Gate = std::function<bool(
        const falcon::drives::MarketPluginEntry& entry,
        const std::string& publisher_id)>;

    MarketInstallService(std::string plugins_dir, std::string quarantine_dir);

    /// Path of the shared permission store (<quarantine>/permissions.json).
    std::string permission_store_path() const;

    /// Verify and install from a local signed index file.
    MarketInstallOutcome install_from_index(const std::string& index_path,
                                            Gate gate);

private:
    std::string plugins_dir_;
    std::string quarantine_dir_;
};

} // namespace falcon::desktop
