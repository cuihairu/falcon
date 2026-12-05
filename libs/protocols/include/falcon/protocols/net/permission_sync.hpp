/**
 * @file permission_sync.hpp
 * @brief 按设备授权变更同步：广播 + 版本门去重 + 快照补档（todo DDC-010 模块级）
 * @author Falcon Team
 * @date 2026-12-05
 *
 * DDC-010 验收「在线成员收到撤销后拒绝该设备的新连接和操作」的复制编排
 * 层（授权表复制态语义本身在 device_permission.hpp，DDC-008 模块）：
 *
 *   - 发送侧 PermissionChangeBroadcaster：本地变更（grant/revoke 的返回
 *     值）向全部**在线**同伴广播；至少一次投递——重复投递由接收端版本门
 *     幂等去重（kDuplicate），本侧不做确认/重传记账。actor 自己不回声。
 *   - 接收侧 PermissionChangeApplier：收到变更 → apply_remote_change 版本
 *     门入账；kDuplicate 就地吞掉（去重语义的接收端）；kGap → 经补档缝向
 *     来源请求快照，快照到达经 import_snapshot 整表种子/替换（本地不落后
 *     于快照则幂等忽略），补档后同变更重投即 kDuplicate（缺口已填平）。
 *     kMalformed（版本恰为本地+1 但链自相矛盾）不拉快照——版本门已在链
 *     判定前拦截真缺口，到得了 kMalformed 的都是分歧链，补档不可解。
 *
 * 与 group_sync（DDC-007c）同构但无组键：每台设备只持**一份**授权表
 *（我允许哪些设备对我做什么），快照整发无 key。撤销的线面执行点（收到
 * 撤销后拒绝新连接/操作）= 各能力门 check()（008/008a/b/c 已接），本模块
 * 只保证「撤销尽快到达所有在线副本」。传输缝（PermissionChangeSink 等）
 * 为 std::function：测试注入进程内回环，真传输面随 DDC-002b 数据通道批
 * 接线。「未取得最新撤销状态的目标设备」的安全策略（fail-closed 窗口等）
 * 归 DDC-012 离线冲突处理一并钉。接缝风格与 device_group 一致：全部入口
 * 一把互斥。
 */

#pragma once

#include <falcon/protocols/net/device_permission.hpp>

#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace falcon::net {

/// 授权变更投递缝：把一条带版本的授权变更投给一台在线同伴
using PermissionChangeSink =
    std::function<void(const std::string& peer_id,
                       const PermissionChange& change)>;

/// 授权表快照投递缝：整表投给一台对端（补档响应/新同伴种子）
using PermissionSnapshotSink =
    std::function<void(const std::string& peer_id,
                       const DevicePermissionStore::Snapshot& snapshot)>;

/// 快照补档请求缝：接收端缺口（kGap）时向来源拉整表（单表设备无键）
using PermissionSnapshotRequester =
    std::function<void(const std::string& from_peer)>;

/**
 * @brief 发送侧：授权变更向在线同伴广播（至少一次，去重归接收端）。
 *
 * 在线名册由上层连接面维护（peer_online/peer_offline）；未注入 sink 时
 * broadcast 到不了任何对端——返回 false 由调用方决定补救（上层重试）。
 */
class PermissionChangeBroadcaster {
public:
    /// @param perms 本端授权表副本（快照整发的数据源）
    explicit PermissionChangeBroadcaster(DevicePermissionStore& perms);

    void set_change_sink(PermissionChangeSink sink);
    void set_snapshot_sink(PermissionSnapshotSink sink);

    /// 在线名册维护（device_id 归一化小写、去重；actor 注册了也会被
    /// broadcast 剔除——本端不回声）
    void peer_online(const std::string& peer_id);
    void peer_offline(const std::string& peer_id);
    std::vector<std::string> online_peers() const;

    /// 广播一条变更：逐台在线同伴投递（actor 除外）。至少送达一台返回
    /// true；零在线同伴 / 未注入 sink 返回 false。
    bool broadcast(const PermissionChange& change);

    /// 授权表快照整发（补档响应/种子）。空表（version 0）也照发——
    /// default-deny 的空表本身是合法状态。
    bool send_snapshot(const std::string& peer_id);

private:
    DevicePermissionStore& perms_;
    PermissionChangeSink change_sink_;
    PermissionSnapshotSink snapshot_sink_;
    std::set<std::string> online_;
    mutable std::mutex mutex_;
};

/**
 * @brief 接收侧：版本门去重入账 + 缺口快照补档。
 *
 * receive 的判定即 apply_remote_change；仅 kGap 且注入了补档缝时向
 * from_peer 发快照请求（from_peer 空 = 来源未知，不请求，状态原样交
 * 调用方）。快照响应走 receive_snapshot。
 */
class PermissionChangeApplier {
public:
    explicit PermissionChangeApplier(DevicePermissionStore& perms);

    void set_snapshot_requester(PermissionSnapshotRequester requester);

    /// 收到一条变更（去重 kDuplicate / 入账 kApplied / 缺口补档请求 /
    /// 拒收 kMalformed——不推进版本也不拉快照）
    ApplyPermissionStatus receive(const PermissionChange& change,
                                  const std::string& from_peer = {});

    /// 收到快照（补档响应）：import_snapshot 整表种子/替换；本地版本
    /// 不落后于快照则幂等忽略返回 false
    bool receive_snapshot(const DevicePermissionStore::Snapshot& state);

private:
    DevicePermissionStore& perms_;
    PermissionSnapshotRequester requester_;
    std::mutex mutex_;
};

} // namespace falcon::net
