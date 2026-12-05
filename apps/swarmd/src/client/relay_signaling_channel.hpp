#pragma once

// ============================================================================
// RelaySignalingChannel：受认证信令缝（DDC-003a）——falcon::net::
// ISignalingChannel 的 relay 背书实现。DeviceChannelSession（DDC-002b）
// 的描述/trickle 候选互换跑在 SwarmRelayClient 会话上：IDENT（Ed25519
// 签名绑定）+ 会话级 AES-256-GCM（服务器零知识）。
//
// 「受认证」在本模块的落点：
//   - 本端身份 = IDENT 绑定的 Ed25519 节点身份（SwarmRelayClient start）；
//   - 对端绑定 = 接受策略只认 config.peer_node 发起的会话，其他节点一律
//     拒绝；open_session 也只对 peer_node 发起——双向都钉在登记对端上。
//
// 生命周期（linker 线程独管连接面）：factory 建 client → start（IDENT）
// → open_session(peer) → 就绪后重放缓存的外发面（最新描述 + 全部候选，
// 到达序保持）；会话断（对端拒绝/传输断/空闲回收）→ 指数退避重建
// （base 起、×2 封顶 cap，重连成功归位 base）。post 在未就绪/断线期间
// 只入缓存，就绪即重放——重放造成的对端乱序（候选先于描述）由
// DeviceChannelSession 的早到候选缓冲消化，不在此处保序。
//
// 有界：wait 至多 timeout_ms（信令静默回空消息，消费方按短片轮询）；post
// 非阻塞。析构有界：linker 至多滞留一轮 start+open 超时（秒级）。
// ============================================================================

#include <falcon/protocols/net/device_channel.hpp>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "swarm_relay_client.hpp"

namespace falcon::swarm {

struct RelaySignalingConfig {
    /// 受认证对端：只接受该 node id 发起的会话；open_session 的目标
    std::string peer_node;
    /// 重连退避基值/帽（指数 ×2；成功归位基值）
    int retry_base_ms = 200;
    int retry_cap_ms = 4000;
    std::chrono::milliseconds connect_timeout{2000};
    std::chrono::milliseconds ident_timeout{2000};
    std::chrono::milliseconds open_timeout{3000};
};

class RelaySignalingChannel : public falcon::net::ISignalingChannel {
public:
    /// client 工厂：宿主装配（端点/bearer/本端密钥）。每次重连建新实例
    ///（SwarmRelayClient 无自动重连——连接死即实例废，重连即全新会话）。
    /// 工厂读宿主可变端点即得「服务恢复后重连成功」。
    using ClientFactory =
        std::function<std::unique_ptr<SwarmRelayClient>()>;

    RelaySignalingChannel(RelaySignalingConfig config, ClientFactory factory);
    ~RelaySignalingChannel() override;

    RelaySignalingChannel(const RelaySignalingChannel&) = delete;
    RelaySignalingChannel& operator=(const RelaySignalingChannel&) = delete;

    // ISignalingChannel（post 可在任意线程；wait 一般是会话 open 线程）
    void post_description(const std::string& sdp) override;
    void post_candidate(const std::string& candidate) override;
    falcon::net::SignalingMessage wait(int timeout_ms) override;

    /// 信令会话就绪（对 peer 的 relay 会话已激活）
    bool signaling_ready() const;
    /// 就绪会话 id（未就绪空串）
    std::string session_id() const;
    /// 连接尝试次数（成功与失败都计；退避观测面）
    int connect_attempts() const;

private:
    void linker_loop();
    void on_relay_message(const std::string& plaintext);
    void on_session_closed();
    /// 就绪后送出缓存的外发面（最新描述 + 全部候选；锁外发送）
    void replay_outbound();
    /// 摘链（【无锁】调用）：SwarmRelayClient::stop 会 join 其 worker，
    /// worker 上的消息回调要进 mutex_——持锁停链 = join 等回调、回调等锁
    /// 的互等死锁，故先锁内快照指针，锁外停
    void teardown_chain();

    RelaySignalingConfig config_;
    ClientFactory factory_;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool stop_ = false;
    bool ready_ = false;
    bool session_down_ = false;
    int attempts_ = 0;
    std::string session_id_;
    std::unique_ptr<SwarmRelayClient> client_;

    /// 外发缓存：描述最新胜出、候选按到达序全量（就绪即重放）
    std::string out_sdp_;
    std::vector<std::string> out_candidates_;
    /// 入站队列（wait 消费）
    std::deque<falcon::net::SignalingMessage> inbound_;

    std::thread linker_;
};

}  // namespace falcon::swarm
