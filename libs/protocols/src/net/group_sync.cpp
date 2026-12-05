/**
 * @file group_sync.cpp
 * @brief 组成员变更同步实现——正文见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "falcon/protocols/net/group_sync.hpp"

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
/* GroupChangeBroadcaster                                              */
/* ------------------------------------------------------------------ */

GroupChangeBroadcaster::GroupChangeBroadcaster(DeviceGroupStore& groups)
    : groups_(groups)
{
}

void GroupChangeBroadcaster::set_change_sink(ChangeSink sink)
{
    std::lock_guard<std::mutex> lock(mutex_);
    change_sink_ = std::move(sink);
}

void GroupChangeBroadcaster::set_snapshot_sink(SnapshotSink sink)
{
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_sink_ = std::move(sink);
}

void GroupChangeBroadcaster::peer_online(const std::string& peer_id)
{
    const std::string peer = norm_id(peer_id);
    if (peer.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    online_.insert(peer);
}

void GroupChangeBroadcaster::peer_offline(const std::string& peer_id)
{
    std::lock_guard<std::mutex> lock(mutex_);
    online_.erase(norm_id(peer_id));
}

std::vector<std::string> GroupChangeBroadcaster::online_peers() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return std::vector<std::string>(online_.begin(), online_.end());
}

bool GroupChangeBroadcaster::broadcast(const GroupChange& change)
{
    // 快照 sink/名册在锁内取用（sink 本体可能在投递中重入本类，勿持锁回调）
    ChangeSink sink;
    std::vector<std::string> peers;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!change_sink_) {
            return false;
        }
        sink = change_sink_;
        peers.assign(online_.begin(), online_.end());
    }

    // origin 不回声：变更发起者自己的副本已含此变更（本地操作返回值）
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

bool GroupChangeBroadcaster::send_snapshot(const std::string& peer_id,
                                           const std::string& group_id)
{
    SnapshotSink sink;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!snapshot_sink_) {
            return false;
        }
        sink = snapshot_sink_;
    }
    DeviceGroupState state;
    if (!groups_.snapshot(group_id, state)) {
        return false;  // 组不在本地副本：无从补档
    }
    sink(norm_id(peer_id), state);
    return true;
}

/* ------------------------------------------------------------------ */
/* GroupChangeApplier                                                  */
/* ------------------------------------------------------------------ */

GroupChangeApplier::GroupChangeApplier(DeviceGroupStore& groups)
    : groups_(groups)
{
}

void GroupChangeApplier::set_snapshot_requester(SnapshotRequester requester)
{
    std::lock_guard<std::mutex> lock(mutex_);
    requester_ = std::move(requester);
}

ApplyChangeStatus GroupChangeApplier::receive(const GroupChange& change,
                                              const std::string& from_peer)
{
    const ApplyChangeStatus status = groups_.apply_remote_change(change);
    if (status != ApplyChangeStatus::kGap
        && status != ApplyChangeStatus::kUnknownGroup
        && status != ApplyChangeStatus::kFork) {
        return status;  // kApplied / kDuplicate / kMalformed：无补档需求
    }
    if (status == ApplyChangeStatus::kFork) {
        // DDC-012 确定性仲裁：内容指纹字典序小者胜。两侧对同一对指纹
        // 同序比较 → 持败者态的一方拉胜者快照整表替换（两分支共享含
        // 全部既有移除的公共前缀，结构上不可能复活已撤销成员）；持
        // 胜者态的一方静默保持（对端按同一规则自行来拉）。指纹异常
        // 缺失时保守拉平。
        const std::string last =
            groups_.last_change_identity(norm_id(change.group_id));
        if (!last.empty() && change_identity(change) >= last) {
            return status;  // 本端已持胜者：无需补档
        }
    }
    SnapshotRequester requester;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        requester = requester_;
    }
    if (requester && !norm_id(from_peer).empty()) {
        requester(norm_id(from_peer), norm_id(change.group_id));
    }
    return status;
}

bool GroupChangeApplier::receive_snapshot(const DeviceGroupState& snapshot)
{
    // 补档/仲裁响应路径显式允许同版本整表替换：kGap 竞态下快照与本地
    // 同版本（内容相同无副作用）；DDC-012 分叉仲裁的败者拉到的是胜者
    // 同版本表（版本门对同版本不判内容，必须允许替换才收敛）。
    // 持久化恢复等直连调用保持默认保守（同版本幂等忽略）。
    return groups_.import_snapshot(snapshot, /*allow_equal_version=*/true);
}

} // namespace falcon::net
