/**
 * @file group_sync.hpp
 * @brief 组成员变更同步：广播 + 版本门去重 + 快照补档（todo DDC-007c 模块级）
 * @author Falcon Team
 * @date 2026-12-05
 *
 * DDC-007c 验收「新成员加入或退出后，在线设备收到带版本的成员变更并能
 * 去重处理」的复制编排层（成员表复制态语义本身在 device_group.hpp）：
 *
 *   - 发送侧 GroupChangeBroadcaster：本地变更（create/add/remove 的返回
 *     值）向全部**在线**成员广播；至少一次投递——重复投递由接收端版本门
 *     幂等去重（kDuplicate），本侧不做确认/重传记账。发起成员自己不回声
 *    （origin 在在线名册里也被剔除）。
 *   - 接收侧 GroupChangeApplier：收到变更 → apply_remote_change 版本门
 *     入账；kDuplicate 就地吞掉（去重语义的接收端）；kGap / kUnknownGroup
 *     → 经补档缝向来源请求快照，快照到达经 import_snapshot 整表种子/
 *     替换，补档后同变更重投即 kDuplicate（缺口已填平）。
 *   - 离线并发分叉（DDC-012）：同版本不同内容指纹 = kFork。确定性仲裁
 *     「指纹字典序小者胜」：两侧对同一对指纹同序比较，持败者态的一方
 *     拉胜者快照整表替换，持胜者态的一方静默保持——不并集合并（两分
 *     支共享含全部既有移除的公共前缀，整表替换结构上不可能复活已撤销
 *     成员），两侧收敛到同一胜者表。
 *
 * 传输缝（ChangeSink/SnapshotSink/SnapshotRequester）为 std::function：
 * 测试注入进程内回环，真传输面（点对点信道）随 DDC-002b 数据通道批接线。
 * 接缝风格与 device_group 一致：全部入口一把互斥。
 */

#pragma once

#include <falcon/protocols/net/device_group.hpp>

#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace falcon::net {

/// 变更投递缝：把一条带版本的成员变更投给一台在线成员
using ChangeSink = std::function<void(const std::string& peer_id,
                                      const GroupChange& change)>;

/// 快照投递缝：把一份组状态整表投给一台对端（补档响应/新成员种子）
using SnapshotSink = std::function<void(const std::string& peer_id,
                                        const DeviceGroupState& snapshot)>;

/// 快照补档请求缝：接收端缺口（kGap/未知组）时向来源拉快照
using SnapshotRequester = std::function<void(const std::string& from_peer,
                                             const std::string& group_id)>;

/**
 * @brief 发送侧：成员表变更向在线成员广播（至少一次，去重归接收端）。
 *
 * 在线名册由上层连接面维护（peer_online/peer_offline）；未注入 sink 时
 * broadcast 只更新不了对端——返回 false 由调用方决定补救（上层重试）。
 */
class GroupChangeBroadcaster {
public:
    /// @param groups 本端成员表副本（快照整发的数据源）
    explicit GroupChangeBroadcaster(DeviceGroupStore& groups);

    void set_change_sink(ChangeSink sink);
    void set_snapshot_sink(SnapshotSink sink);

    /// 在线名册维护（device_id 归一化小写、去重；origin 注册了也会被
    /// broadcast 剔除——本端不回声）
    void peer_online(const std::string& peer_id);
    void peer_offline(const std::string& peer_id);
    std::vector<std::string> online_peers() const;

    /// 广播一条变更：逐台在线成员投递（origin 除外）。至少送达一台返回
    /// true；零在线成员 / 未注入 sink 返回 false。
    bool broadcast(const GroupChange& change);

    /// 快照整发（补档响应/种子）。组不在本地副本 → false 不投递。
    bool send_snapshot(const std::string& peer_id, const std::string& group_id);

private:
    DeviceGroupStore& groups_;
    ChangeSink change_sink_;
    SnapshotSink snapshot_sink_;
    std::set<std::string> online_;
    mutable std::mutex mutex_;
};

/**
 * @brief 接收侧：版本门去重入账 + 缺口/分叉快照补档。
 *
 * receive 的判定即 apply_remote_change；kGap / kUnknownGroup 且注入了
 * 补档缝时向 from_peer 发快照请求（from_peer 空 = 来源未知，不请求，
 * 状态原样交调用方）。kFork（DDC-012）先按「指纹字典序小者胜」自判：
 * 本端持败者态才请求补档（同 from_peer 规则），持胜者态原样上抛不
 * 请求。快照响应走 receive_snapshot。
 */
class GroupChangeApplier {
public:
    explicit GroupChangeApplier(DeviceGroupStore& groups);

    void set_snapshot_requester(SnapshotRequester requester);

    /// 收到一条变更（去重 kDuplicate / 入账 kApplied / 缺口补档请求）
    ApplyChangeStatus receive(const GroupChange& change,
                              const std::string& from_peer = {});

    /// 收到快照（补档响应 / DDC-012 仲裁胜者表）：整表种子/替换，显式
    /// 允许同版本替换（败者拉到的胜者表与本地同版本；直连的持久化
    /// 恢复路径保持默认保守同版本忽略）
    bool receive_snapshot(const DeviceGroupState& snapshot);

private:
    DeviceGroupStore& groups_;
    SnapshotRequester requester_;
    std::mutex mutex_;
};

} // namespace falcon::net
