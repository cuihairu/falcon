/**
 * @file market_permissions.hpp
 * @brief Market permission store and install gate (PLUGIN-MARKET-001, slice 4)
 *
 * The permission layer of the signed marketplace. Installs are gated on an
 * explicit approval: a permission set granted once is persisted per
 * (plugin, publisher) pair and silently accepted afterwards, while any
 * permission expansion — or a same-named plugin signed by a different
 * publisher — must be approved again. This is the seam the permission UI
 * (desktop) and the updater CLI both consume: the store holds the decision,
 * the updater only asks.
 *
 * The store is a small JSON document; a malformed or missing file is treated
 * as "no grants", never as an error that would silently install plugins.
 */

#pragma once

#include <string>
#include <vector>

namespace falcon::drives {

struct PermissionGrant {
    std::string plugin;
    std::string publisher_id;
    std::vector<std::string> permissions;
};

/// Persistent store of market install approvals.
class MarketPermissionStore {
public:
    explicit MarketPermissionStore(std::string path);

    /// True when an existing grant covers `plugin` signed by `publisher_id`
    /// with at least the requested permissions. A request with no
    /// permissions needs no grant and is always approved.
    bool approved(const std::string& plugin,
                  const std::string& publisher_id,
                  const std::vector<std::string>& permissions) const;

    /// Record (or replace) the grant for `plugin`. Persists immediately.
    /// The stored permission set is deduplicated and sorted so that an
    /// equal request is always covered regardless of order.
    bool approve(const std::string& plugin,
                 const std::string& publisher_id,
                 std::vector<std::string> permissions);

    /// Remove the grant for `plugin`. Returns true when one existed.
    bool revoke(const std::string& plugin);

    /// All recorded grants (plugin order is unspecified).
    std::vector<PermissionGrant> grants() const;

    const std::string& path() const { return path_; }

private:
    bool save() const;

    std::string path_;
    std::vector<PermissionGrant> grants_;
};

} // namespace falcon::drives
