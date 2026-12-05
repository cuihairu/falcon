/**
 * @file permission_sync.cpp
 * @brief 按设备授权变更同步实现——正文见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "falcon/protocols/net/permission_sync.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

namespace falcon::net {
namespace {

std::string norm_id(const std::string& id)
{
    std::string out;
    out.reserve(id.size());
    for (char c : id) {
        out.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

} // namespace

/* ------------------------------------------------------------------ */
/* PermissionChangeBroadcaster                                         */
/* ------------------------------------------------------------------ */

PermissionChangeBroadcaster::PermissionChangeBroadcaster(
    DevicePermissionStore& perms)
    : perms_(perms)
{
}

void PermissionChangeBroadcaster::set_change_sink(PermissionChangeSink sink)
{
    std::lock_guard<std::mutex> lock(mutex_);
    change_sink_ = std::move(sink);
}

void PermissionChangeBroadcaster::set_snapshot_sink(PermissionSnapshotSink sink)
{
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_sink_ = std::move(sink);
}

void PermissionChangeBroadcaster::peer_online(const std::string& peer_id)
{
    const std::string peer = norm_id(peer_id);
    if (peer.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    online_.insert(peer);
}

void PermissionChangeBroadcaster::peer_offline(const std::string& peer_id)
{
    std::lock_guard<std::mutex> lock(mutex_);
    online_.erase(norm_id(peer_id));
}

std::vector<std::string> PermissionChangeBroadcaster::online_peers() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return std::vector<std::string>(online_.begin(), online_.end());
}

bool PermissionChangeBroadcaster::broadcast(const PermissionChange& change)
{
    // sink/名册在锁内取用（sink 本体可能在投递中重入本类，勿持锁回调）
    PermissionChangeSink sink;
    std::vector<std::string> peers;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!change_sink_) {
            return false;
        }
        sink = change_sink_;
        peers.assign(online_.begin(), online_.end());
    }

    // actor 不回声：变更发起方自己的副本已含此变更（本地操作返回值）
    const std::string origin = norm_id(change.actor_id);
    bool delivered = false;
    for (const std::string& peer : peers) {
        if (peer == origin) {
            continue;
        }
        sink(peer, change);
        delivered = true;
    }
    return delivered;
}

bool PermissionChangeBroadcaster::send_snapshot(const std::string& peer_id)
{
    PermissionSnapshotSink sink;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!snapshot_sink_) {
            return false;
        }
        sink = snapshot_sink_;
    }
    // 单表设备：快照无键、恒可得（空表 version 0 也是合法种子）
    sink(norm_id(peer_id), perms_.snapshot());
    return true;
}

/* ------------------------------------------------------------------ */
/* PermissionChangeApplier                                             */
/* ------------------------------------------------------------------ */

PermissionChangeApplier::PermissionChangeApplier(DevicePermissionStore& perms)
    : perms_(perms)
{
}

void PermissionChangeApplier::set_snapshot_requester(
    PermissionSnapshotRequester requester)
{
    std::lock_guard<std::mutex> lock(mutex_);
    requester_ = std::move(requester);
}

ApplyPermissionStatus PermissionChangeApplier::receive(
    const PermissionChange& change, const std::string& from_peer)
{
    const ApplyPermissionStatus status = perms_.apply_remote_change(change);
    if (status != ApplyPermissionStatus::kGap) {
        return status;  // kApplied / kDuplicate / kMalformed：无补档需求
    }
    PermissionSnapshotRequester requester;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        requester = requester_;
    }
    if (requester && !norm_id(from_peer).empty()) {
        requester(norm_id(from_peer));
    }
    return status;
}

bool PermissionChangeApplier::receive_snapshot(
    const DevicePermissionStore::Snapshot& state)
{
    return perms_.import_snapshot(state);
}

} // namespace falcon::net
