/**
 * @file group_channel.hpp
 * @brief 组状态同步的真信道接线（DDC-007c「真信道随 DDC-002b 批接线」
 *        条款）：设备间加密数据通道（DeviceChannelSession）承载
 *        GroupChangeBroadcaster / GroupChangeApplier 的三条传输缝。
 * @author Falcon Team
 * @date 2026-12-05
 *
 * 线格式（帧信封，全帧定长前缀 + 类型字节 + 长度前缀编码载荷）：与
 * change_identity 同款确定性序列化风格，不依赖 JSON 库（nlohmann 在
 * protocols 是可选件，编解码不得在缺席面编译分叉）：
 *   "GRP1\n" + kind + 载荷
 *   kind 0x01 = 成员变更（GroupChange）
 *   kind 0x02 = 组状态快照（DeviceGroupState）
 *   kind 0x03 = 补档请求（只带组 id）
 * 解码严格：信封/类型不匹配、字段截断、载荷尾随垃圾一律 false——
 * 调用方丢弃不入账（applier 的版本门/形状门再拦一层，双层不互信）。
 *
 * GroupSyncMux（每节点一枚）：bind() 一次性接走 broadcaster/applier 的
 * 三条缝（sink 按 peer_id 寻路到对应通道），attach() 每对端一条已开
 * 通道（各起一个 pump 线程：wait_message 有界收帧→解帧入账；快照请求
 * 反向触发 send_snapshot）。生命周期约定：mux 先于其引用的全部通道
 * 析构（pump 引用通道，通道一死 pump 必须已停）。
 *
 * 至少一次语义：send 失败（通道已关）即该对端此帧未达，重试归上层
 * 连接面（与 broadcaster 的「至少一台送达」判定同一姿态）；帧去重归
 * applier 版本门。
 */

#pragma once

#include <falcon/protocols/net/device_channel.hpp>
#include <falcon/protocols/net/group_sync.hpp>

#include <condition_variable>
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

/// 单帧类型判定（信封前缀 + kind 字节；解复用与测试用）
enum class GroupFrameKind {
    kNone = 0,
    kChange,
    kSnapshot,
    kSnapshotRequest,
};
GroupFrameKind group_frame_kind(const std::string& frame);

/**
 * @brief 组同步信道复用器：一对多端加密通道上接组状态同步三缝。
 *
 * 用法：bind(broadcaster, applier) 一次；每条已 open 的对端通道
 * attach(peer_id, channel)（在线名册仍由持有方经 broadcaster 维护）。
 * 之后 broadcast/send_snapshot 走通道发帧；对端帧经 pump 入本端
 * applier（receive 的 from_peer = attach 时的 peer_id）。
 */
class GroupSyncMux {
public:
    GroupSyncMux() = default;
    ~GroupSyncMux();

    GroupSyncMux(const GroupSyncMux&) = delete;
    GroupSyncMux& operator=(const GroupSyncMux&) = delete;

    /// 一次性接缝（重复 bind 置换 sink；测试面便利，生产只调一次）
    void bind(GroupChangeBroadcaster& broadcaster, GroupChangeApplier& applier);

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
    /// sink 寻路：peer 的通道在位即发帧（锁外发送）
    void send_to_peer(const std::string& peer_id, const std::string& frame);

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool stop_ = false;
    /// 唯一_ptr 持有：pump 线程持 Pump*（元素指针稳定，后续 attach 入列
    /// 不失效在跑 pump 的引用）
    std::vector<std::unique_ptr<Pump>> pumps_;

    GroupChangeBroadcaster* broadcaster_ = nullptr;
    GroupChangeApplier* applier_ = nullptr;
};

} // namespace falcon::net
