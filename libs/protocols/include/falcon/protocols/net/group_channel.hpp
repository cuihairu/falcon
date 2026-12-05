/**
 * @file group_channel.hpp
 * @brief 组与授权同步的真信道接线（DDC-007c「真信道随 DDC-002b 批接线」
 *        条款 + DDC-010 传输面条款）：设备间加密数据通道
 *        （DeviceChannelSession）承载组同步（DDC-007c）与按设备授权
 *        同步（DDC-010）各自的广播/补档传输缝。
 * @author Falcon Team
 * @date 2026-12-06
 *
 * 线格式（帧信封，全帧定长前缀 + 类型字节 + 长度前缀编码载荷）：与
 * change_identity 同款确定性序列化风格，不依赖 JSON 库（nlohmann 在
 * protocols 是可选件，编解码不得在缺席面编译分叉）：
 *   "GRP1\n" + kind + 载荷
 *   kind 0x01 = 成员变更（GroupChange）
 *   kind 0x02 = 组状态快照（DeviceGroupState）
 *   kind 0x03 = 组补档请求（只带组 id）
 *   kind 0x04 = 授权变更（PermissionChange，DDC-010）
 *   kind 0x05 = 授权表快照（DevicePermissionStore::Snapshot，DDC-010）
 *   kind 0x06 = 授权表补档请求（无载荷：单表设备无键，DDC-010）
 *   kind 0x07 = 邀请入组请求（InviteJoinRequest，DDC-007b）
 *   kind 0x08 = 邀请入组应答（InviteJoinAck，DDC-007b）
 * 解码严格：信封/类型不匹配、字段截断、载荷尾随垃圾一律 false——
 * 调用方丢弃不入账（applier 的版本门/形状门再拦一层，双层不互信）。
 *
 * SyncChannelMux（每节点一枚）：bind_group() / bind_permissions() 把
 * 两族同步各自的缝接进来（sink 按 peer_id 寻路到对应通道），attach()
 * 每对端一条已开通道（各起**一个** pump 线程：wait_message 有界收帧→
 * 按 kind 分流入账；快照请求反向触发 send_snapshot——一通道一泵，两族
 * 帧共用，避免多泵并发 wait_message 抢帧）。生命周期约定：mux 先于其
 * 引用的全部通道析构（pump 引用通道，通道一死 pump 必须已停）。
 *
 * 至少一次语义：send 失败（通道已关）即该对端此帧未达，重试归上层
 * 连接面（与 broadcaster 的「至少一台送达」判定同一姿态）；帧去重归
 * applier 版本门。
 */

#pragma once

#include <falcon/protocols/net/device_channel.hpp>
#include <falcon/protocols/net/group_sync.hpp>
#include <falcon/protocols/net/permission_sync.hpp>

#include <array>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace falcon::net {

/// 帧编解码（含信封；往返等值，格式见文件头）
std::string encode_group_change(const GroupChange& change);
bool decode_group_change(const std::string& frame, GroupChange& out);
std::string encode_group_snapshot(const DeviceGroupState& state);
bool decode_group_snapshot(const std::string& frame, DeviceGroupState& out);
std::string encode_snapshot_request(const std::string& group_id);
bool decode_snapshot_request(const std::string& frame, std::string& group_id);

/// 授权同步帧编解码（同信封同基元；格式见文件头 kind 0x04..0x06）
std::string encode_permission_change(const PermissionChange& change);
bool decode_permission_change(const std::string& frame, PermissionChange& out);
std::string encode_permission_snapshot(
    const DevicePermissionStore::Snapshot& state);
bool decode_permission_snapshot(const std::string& frame,
                                DevicePermissionStore::Snapshot& out);
/// 补档请求无载荷（单表无键）；帧必须恰为信封+kind
std::string encode_permission_snapshot_request();
bool decode_permission_snapshot_request(const std::string& frame);

/* ---- 邀请入组握手帧（kind 0x07/0x08；DDC-007b 传输面） ---- */

/// 加入设备 → 主持成员：签名邀请 + 加入身份 + 占有性证明签名
///（证明文规范形与验收语义见 device_group.hpp 的
/// invite_join_proof_message / accept_remote_join；私钥不出设备）
struct InviteJoinRequest {
    SignedGroupInvite invite;
    std::string joining_device_id;  ///< 64 hex = 其 Ed25519 公钥
    std::string joining_name;
    std::array<uint8_t, 64> proof{};
};

/// 主持成员 → 加入设备：消费结果（kNone 时组 id 与入组后版本有定义；
/// 入组变更本身由组同步帧 0x01/0x02 链传播，加入侧经既有补档缝种子）
struct InviteJoinAck {
    InviteJoinError error = InviteJoinError::kNone;
    std::string group_id;
    std::int64_t version = 0;
};

std::string encode_invite_join_request(const InviteJoinRequest& request);
bool decode_invite_join_request(const std::string& frame,
                                InviteJoinRequest& out);
std::string encode_invite_join_ack(const InviteJoinAck& ack);
bool decode_invite_join_ack(const std::string& frame, InviteJoinAck& out);

/// 单帧类型判定（信封前缀 + kind 字节；解复用与测试用）
enum class GroupFrameKind {
    kNone = 0,
    kChange,
    kSnapshot,
    kSnapshotRequest,
    kPermChange,
    kPermSnapshot,
    kPermSnapshotRequest,
    kInviteJoinRequest,
    kInviteJoinAck,
};
GroupFrameKind group_frame_kind(const std::string& frame);

/**
 * @brief 同步信道复用器：一对多端加密通道上接组/授权两族同步三缝。
 *
 * 用法：bind_group(broadcaster, applier)（必接）与 bind_permissions()
 * （可选，DDC-010）各一次；每条已 open 的对端通道 attach(peer_id,
 * channel)（在线名册仍由持有方经 broadcaster 维护）。之后 broadcast/
 * send_snapshot 走通道发帧；对端帧经 pump 按 kind 入对应族 applier
 * （receive 的 from_peer = attach 时的 peer_id）。
 */
class SyncChannelMux {
public:
    SyncChannelMux() = default;
    ~SyncChannelMux();

    SyncChannelMux(const SyncChannelMux&) = delete;
    SyncChannelMux& operator=(const SyncChannelMux&) = delete;

    /// 一次性接组同步三缝（重复接置换 sink；测试面便利，生产只调一次）
    void bind_group(GroupChangeBroadcaster& broadcaster,
                    GroupChangeApplier& applier);

    /// 一次性接授权同步三缝（可选；未接时授权帧收下即丢）
    void bind_permissions(PermissionChangeBroadcaster& broadcaster,
                          PermissionChangeApplier& applier);

    /* ---- 邀请入组握手（DDC-007b 传输面；主持成员/加入设备各接一侧） ---- */

    /// 主持成员侧：处理入组请求，返回的 ack 由 mux 回投给来源对端
    ///（典型实现调 accept_remote_join 并随 ack 走组广播链）
    using InviteJoinHandler = std::function<InviteJoinAck(
        const InviteJoinRequest& request, const std::string& from_peer)>;
    /// 加入设备侧：收到主持成员的消费结果
    using InviteJoinAckSink = std::function<void(
        const InviteJoinAck& ack, const std::string& from_peer)>;

    void bind_invites(InviteJoinHandler handler);
    void bind_invite_acks(InviteJoinAckSink sink);
    /// 加入设备主动发起（发送只走通道寻路，不要求本端有任何 bind）
    bool send_invite_join(const std::string& peer_id,
                          const InviteJoinRequest& request);

    /// 挂一条已 open 的对端通道（起 pump）；对端已挂返回 false
    bool attach(const std::string& peer_id, DeviceChannelSession& channel);
    /// 摘链停 pump（通道析构前必须先 detach 或整mux析构）
    void detach(const std::string& peer_id);
    std::vector<std::string> attached_peers() const;

private:
    struct Pump {
        std::string peer_id;
        DeviceChannelSession* channel = nullptr;
        std::thread thread;
    };

    void pump_loop(Pump& pump);
    void handle_frame(const Pump& pump, const std::string& frame);
    /// sink 寻路：peer 的通道在位即发帧（锁外发送）；返回通道是否在位
    bool send_to_peer(const std::string& peer_id, const std::string& frame);

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool stop_ = false;
    /// 唯一_ptr 持有：pump 线程持 Pump*（元素指针稳定，后续 attach 入列
    /// 不失效在跑 pump 的引用）
    std::vector<std::unique_ptr<Pump>> pumps_;

    GroupChangeBroadcaster* broadcaster_ = nullptr;
    GroupChangeApplier* applier_ = nullptr;
    PermissionChangeBroadcaster* perms_broadcaster_ = nullptr;
    PermissionChangeApplier* perms_applier_ = nullptr;
    InviteJoinHandler invite_handler_;
    InviteJoinAckSink ack_sink_;
};

} // namespace falcon::net
