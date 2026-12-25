/**
 * @file connects_permission_store.hpp
 * @brief Device permission store backed by connects PermissionStore (DLC-107e)
 *
 * Same surface as falcon::net::DevicePermissionStore, with grants/revokes
 * reissued as connects-signed permission records (sequence-gated, roster
 * membership enforced). Revocation applies immediately: subsequent checks
 * against the revoked capability are denied; the download module keeps no
 * second copy of authorization state.
 */

#pragma once

#include <falcon/connects/identity.hpp>
#include <falcon/connects/permission.hpp>
#include <falcon/protocols/net/device_permission.hpp>

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace falcon::daemon::rpc {

class ConnectsPermissionStore {
public:
    struct Snapshot {
        std::int64_t version = 0;
        std::vector<falcon::net::DeviceGrant> grants;
    };

    explicit ConnectsPermissionStore(std::function<std::int64_t()> now = {});
    ConnectsPermissionStore(const ConnectsPermissionStore&) = delete;
    ConnectsPermissionStore& operator=(const ConnectsPermissionStore&) = delete;

    /// Signing identity for locally issued records (daemon identity; DLC-107a).
    void set_identity(falcon::connects::DeviceIdentity identity);

    falcon::net::PermissionChange grant(const std::string& peer_id,
                                        falcon::net::DeviceCapability capability,
                                        const std::string& actor_id);
    falcon::net::PermissionChange revoke(const std::string& peer_id,
                                         falcon::net::DeviceCapability capability,
                                         const std::string& actor_id);
    [[nodiscard]] bool check(const std::string& peer_id,
                             falcon::net::DeviceCapability capability) const;
    falcon::net::ApplyPermissionStatus apply_remote_change(
        const falcon::net::PermissionChange& change);
    [[nodiscard]] std::vector<falcon::net::DeviceGrant> grants() const;
    [[nodiscard]] Snapshot snapshot() const;
    void import_snapshot(const Snapshot& snap);

private:
    using GrantKey = std::pair<std::string, falcon::net::DeviceCapability>;

    static falcon::connects::GroupPublicKey key_from_device_id(
        const std::string& device_id);
    static falcon::connects::Capability to_connect_capability(
        falcon::net::DeviceCapability capability);
    static std::string norm_id(const std::string& value);
    bool issue_record_locked(falcon::connects::PermissionRecordKind kind,
                             const falcon::connects::GroupPublicKey& subject,
                             falcon::connects::Capability capability);

    std::function<std::int64_t()> now_;
    mutable std::mutex mutex_;
    falcon::connects::DeviceIdentity identity_{};
    falcon::connects::GroupRoster roster_;
    falcon::connects::PermissionStore store_;
    std::map<GrantKey, falcon::net::DeviceGrant> grants_;
    std::int64_t version_ = 0;
    std::uint64_t next_sequence_ = 1;
};

} // namespace falcon::daemon::rpc
