/**
 * @file connects_group_store.hpp
 * @brief Device-group store backed by the connects GroupRoster (DLC-107d)
 *
 * Same surface as falcon::net::DeviceGroupStore, with the member-recovery and
 * change records reimplemented on the connects trust model: records issued
 * locally are signed with the daemon identity, and replay/sequence checks
 * (connects GroupRoster) replace the version counter. A device removed from
 * the roster cannot rejoin through a replayed (old-sequence) record.
 */

#pragma once

#include <falcon/connects/group.hpp>
#include <falcon/connects/identity.hpp>
#include <falcon/protocols/net/device_group.hpp>

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace falcon::daemon::rpc {

class ConnectsGroupStore {
public:
    explicit ConnectsGroupStore(std::function<std::int64_t()> now = {});
    ConnectsGroupStore(const ConnectsGroupStore&) = delete;
    ConnectsGroupStore& operator=(const ConnectsGroupStore&) = delete;

    /// Signing identity for locally issued records (daemon identity; DLC-107a).
    void set_identity(falcon::connects::DeviceIdentity identity);

    falcon::net::DeviceGroupState create_group(const std::string& name,
                                               const std::string& creator_id,
                                               const std::string& creator_name);
    falcon::net::GroupChange add_member(const std::string& group_id,
                                        const falcon::net::GroupMember& member,
                                        const std::string& actor_id);
    falcon::net::GroupChange remove_member(const std::string& group_id,
                                           const std::string& device_id,
                                           const std::string& actor_id);
    falcon::net::ApplyChangeStatus apply_remote_change(
        const falcon::net::GroupChange& change);
    bool import_snapshot(const falcon::net::DeviceGroupState& state);
    std::vector<falcon::net::DeviceGroupState> groups() const;
    bool snapshot(const std::string& group_id,
                  falcon::net::DeviceGroupState& out) const;
    std::string last_change_identity(const std::string& group_id) const;

private:
    struct GroupEntry {
        falcon::net::DeviceGroupState state;
        std::unique_ptr<falcon::connects::GroupRoster> roster;
        std::uint64_t next_sequence = 1;
    };

    static falcon::connects::GroupPublicKey key_from_device_id(
        const std::string& device_id);
    static std::string device_id_from_key(
        const falcon::connects::GroupPublicKey& key);
    std::string fingerprint(const falcon::net::GroupChange& change) const;
    bool issue_record_locked(GroupEntry& entry, falcon::connects::GroupRecordKind kind,
                             const std::string& device_id,
                             falcon::net::GroupChange& out);

    std::function<std::int64_t()> now_;
    mutable std::mutex mutex_;
    falcon::connects::DeviceIdentity identity_{};
    std::map<std::string, GroupEntry> groups_;
    std::map<std::string, std::string> last_identity_;
};

} // namespace falcon::daemon::rpc
