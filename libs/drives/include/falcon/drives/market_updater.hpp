/**
 * @file market_updater.hpp
 * @brief Independent market updater (PLUGIN-MARKET-001, slice 2)
 *
 * Second deliverable of the signed marketplace: an updater that owns the whole
 * fetch -> verify -> stage -> install chain and runs outside the main program,
 * so the running application never touches a freshly downloaded library. The
 * updater talks to the market index only through an injected fetch function,
 * which keeps the core testable offline (mock index) and lets the standalone
 * updater binary supply curl-backed or file-backed fetches.
 *
 * Verification and installation semantics are those of slice 1:
 * `verify_manifest` (Ed25519 publisher signature + gates) and
 * `MarketInstaller` (quarantine -> SHA-256 -> atomic promote, rollback record).
 * The updater adds no second trust path.
 */

#pragma once

#include <functional>
#include <string>
#include <vector>

#include <falcon/drives/market_manifest.hpp>

namespace falcon::drives {

/// Fetches one resource identified by `url_or_path` and returns its body.
/// An empty return means "unavailable" and is reported as a download failure.
using MarketFetchFn = std::function<std::string(const std::string& url)>;

/// Permission gate consulted per plugin before install. Returning false
/// denies just that plugin; the run continues with the remaining entries.
/// The second argument is the verified publisher identity from the index,
/// so approvals always bind to who signed the plugin.
using MarketGateFn = std::function<bool(const MarketPluginEntry& entry,
                                        const std::string& publisher_id)>;

/// Outcome of one updater run.
struct UpdateReport {
    /// `kOk` when the index was fetched and verified; otherwise the failure
    /// code of the fetch or manifest verification step.
    ManifestStatus status = ManifestStatus::kOk;
    std::string index_url;
    /// Live plugin paths produced by a successful install, in manifest order.
    std::vector<std::string> installed_paths;
    /// One line per plugin that could not be fetched, staged or installed:
    /// "<plugin>: <reason>".
    std::vector<std::string> failures;
    /// True when the index verified but at least one plugin failed.
    bool partial = false;
};

/// Independent updater: fetches the signed index, verifies it, downloads each
/// plugin payload into a staging area and hands each to a `MarketInstaller`.
class MarketUpdater {
public:
    /// `installer` must outlive the updater: the updater only orchestrates it.
    MarketUpdater(MarketInstaller& installer, MarketFetchFn fetch);
    MarketUpdater(const MarketUpdater&) = delete;
    MarketUpdater& operator=(const MarketUpdater&) = delete;

    /// Fetch and verify the index without installing anything.
    ManifestStatus verify_index(const std::string& index_url);

    /// Install a permission gate (PLUGIN-MARKET-001, slice 4). With no gate
    /// set, every verified plugin installs — the gate is opt-in so existing
    /// non-interactive flows keep working.
    void set_gate(MarketGateFn gate);

    /// Fetch, verify and install every plugin listed by the index.
    UpdateReport run(const std::string& index_url);

private:
    MarketInstaller& installer_;
    MarketFetchFn fetch_;
    MarketGateFn gate_;
};

} // namespace falcon::drives
