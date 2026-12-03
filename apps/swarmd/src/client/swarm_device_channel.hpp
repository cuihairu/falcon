#pragma once

// ============================================================================
// SwarmDeviceChannel：直连/relay 通道选择器（DDC-003，
// docs/design/swarm-relay-forwarding.md §7）
//
// 一个对端一条通道：relay 会话（经 SwarmRelayClient）提供密钥协商与
// 兜底传输；直连 UDP 数据报（PeerPunch/ICE 完成后的传输缝——本阶段是
// 回声探活 + 密文数据报的 stand-in，DDC-002b 落地后替换真实传输）。
//
// 策略：
//   - 密钥协商恒走 relay 握手（发起侧 open_session / 接受侧 accept 策略
//     由通道装好）；直连与 relay 数据帧共用同一会话密钥与方向标签，
//     nonce 唯一性由各自计数器保证（直连与 relay 是两条独立计数流）。
//   - 发送：直连探活健康 → 直连数据报（u64be 计数 || ct||tag，UDP 语义
//     允许丢包间隙）；探活连续失败达阈值 → 切 relay（会话不在则先开）。
//   - 恢复：探活恢复成功 → 自动切回直连；relay 会话不再发数据，服务端
//     空闲超时回收（验收③「空闲会话被回收」），会话密钥在本端保留，
//     再次切 relay 时若原会话已被回收则重新握手换新密钥。
//   - block_direct()/unblock_direct()：模拟 NAT drop 的确定性测试缝
//     （探活与数据同缝阻断，PeerPunch 模拟 NAT 证据同款形态）。
//
// 线程模型：start() 起唯一工作线程（UDP 收帧 + 探活调度 + relay 切换）；
// 消息回调在工作线程内、锁外派发（回调可重入 send）。
// ============================================================================

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "swarm_relay_client.hpp"

namespace falcon::swarm {

class SwarmDeviceChannel {
public:
    struct Config {
        std::string peer_node_id;
        bool initiate = true;  // true = 本端发起 relay 会话（一端指定即可）
        std::string direct_host;          // 空 = 无直连候选（纯 relay）
        std::uint16_t direct_port = 0;    // 对端 UDP 端口
        std::uint16_t direct_listen_port = 0;  // 本端 UDP 绑定；0 = 临时
        std::chrono::milliseconds probe_interval{5000};
        std::chrono::milliseconds probe_timeout{400};
        int fail_threshold = 2;           // 连续失败次数 → 切 relay
        std::chrono::milliseconds open_timeout{5000};
    };

    using MessageHandler = std::function<void(const std::string& plaintext)>;

    SwarmDeviceChannel(SwarmRelayClient& relay, Config cfg);
    ~SwarmDeviceChannel();

    SwarmDeviceChannel(const SwarmDeviceChannel&) = delete;
    SwarmDeviceChannel& operator=(const SwarmDeviceChannel&) = delete;

    void set_message_handler(MessageHandler handler);

    // 绑定本端 UDP + 起工作线程；initiate 侧同时发起 relay 会话
    //（阻塞至会话激活或超时——首包发送需要密钥就位）
    bool start();
    void stop();

    // 直连优先，relay 兜底；两端都不可达返回 false
    bool send(const std::string& plaintext);

    // 运行中改设直连候选（PeerPunch 完成后的注入缝）
    void set_direct_peer(const std::string& host, std::uint16_t port);

    // 模拟 NAT drop（测试缝）：探活与数据同缝阻断
    void block_direct();
    void unblock_direct();

    bool using_relay() const;
    bool direct_up() const;
    std::string active_sid() const;

private:
    void run_loop();
    void on_session_active(const std::string& sid, bool initiator);
    void on_session_closed(const std::string& sid, const std::string& reason);
    void on_message(const std::string& sid, const std::string& plaintext);
    bool ensure_session();  // 激活会话不在则按 initiate 角色重建（worker 内）
    bool send_direct_locked(const std::string& plaintext);
    void handle_probe_reply();
    void handle_datagram(const std::string& data);
    bool direct_probe_able_locked();  // 调用方持锁：直连候选在位且未阻断
    // poll 等待时长：探活在途取 probe_timeout，否则 probe_interval
    int probe_pending_probe_wait(int probe_wait_ms, int idle_wait_ms) const;

    SwarmRelayClient& relay_;
    Config cfg_;
    MessageHandler message_handler_;

    mutable std::mutex mutex_;
    std::string sid_;                 // 激活 relay 会话（空 = 无）
    std::vector<std::uint8_t> key_;   // 会话密钥快照（relay 关闭后保留）
    std::uint8_t send_dir_ = kRelayDirInitiatorToAcceptor;
    std::uint8_t recv_dir_ = kRelayDirAcceptorToInitiator;
    // 发送计数 1-based：接收端高水位从 0 起步（0 <= 0 会把首帧当重放拒收）
    std::uint64_t direct_send_counter_ = 1;
    std::uint64_t direct_recv_high_ = 0;  // 直连流已见最大计数（间隙容忍）
    bool using_relay_ = false;
    bool direct_blocked_ = false;     // NAT drop 测试缝
    int direct_fail_streak_ = 0;
    bool probe_pending_ = false;      // 已发探活待回声（区分回声与对端探活）
    bool direct_up_ = false;          // 最近一次探活结论
    bool direct_peer_set_ = false;
    std::string direct_host_;
    std::uint16_t direct_port_ = 0;

    int udp_fd_ = -1;                 // 工作线程独占（stop 经 stop_ 退出）
    std::thread worker_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> running_{false};
};

}  // namespace falcon::swarm
