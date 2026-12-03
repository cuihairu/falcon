#pragma once

// ============================================================================
// SwarmRelayClient：节点侧 relay 转发客户端（DDC-003，
// docs/design/swarm-relay-forwarding.md §2-§3）
//
// 单条 WS（ws://host:port/v1/relay）上完成：
//   IDENT  Ed25519 签名绑定（start() 阻塞限时等服务端 ack）
//   OPEN   发起端：签名临时 X25519 → 等全量 OPENED → 验接受端签名 +
//          指纹自洽 → HKDF 派生会话密钥（open_session 阻塞限时）
//   OFFER  接受端：策略回调判定 → 签名 ACCEPT → 极简 OPENED 回执后激活
//   DATA   AES-256-GCM 逐帧封/开（方向标签 + 单调计数器；TCP 顺序语义
//          下计数器不连续 = 完整性破坏 → 本地拆会话）
//   CLOSE  对端/本端拆除上抛 closed 回调
//
// 服务端零知识：临时 X25519 私钥只在本进程内存，线上只见公钥与签名。
// 线程模型：start() 起唯一工作线程（收帧 + 30s WS ping 保活）；回调在
// 工作线程同步执行。无自动重连——连接死 = 全部会话死（服务端 unbind
// 级联拆除），重连即全新会话；通道选择器（SwarmDeviceChannel）负责重建。
// ============================================================================

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <condition_variable>
#include <string>
#include <thread>
#include <vector>

#include "../common/swarm_relay_proto.hpp"

namespace falcon::swarm {

class SwarmRelayClient {
public:
    struct Config {
        std::string host = "127.0.0.1";
        std::uint16_t port = 0;
        std::string bearer_token;             // 非空才带 Authorization 头
        std::vector<std::uint8_t> private_seed;    // Ed25519 种子（32B）
        std::vector<std::uint8_t> public_key_der;  // DER(SPKI)（IDENT 用）
        std::chrono::milliseconds connect_timeout{3000};
        std::chrono::milliseconds ident_timeout{3000};
        std::chrono::milliseconds open_timeout{10000};
        std::chrono::milliseconds ping_interval{30000};
    };

    // OFFER 呈递（工作线程内）；返回 true = 自动 ACCEPT
    struct OfferInfo {
        std::string sid;
        std::string from;      // 发起端指纹
        std::string from_pub;  // 发起端 Ed25519 公钥 DER hex
        std::string eph_pub;   // 发起端临时 X25519 公钥 hex
    };
    using AcceptPolicy = std::function<bool(const OfferInfo&)>;
    using MessageHandler = std::function<void(const std::string& sid,
                                              const std::string& plaintext)>;
    // reason：服务端 CLOSE 透传 / 本地完整性拆除 = "decrypt" / 传输断 = "disconnect"
    using ClosedHandler = std::function<void(const std::string& sid,
                                             const std::string& reason)>;
    // 会话激活（两端各自触发；initiator = 本端是否发起方——通道选择器
    // 据此对齐直连帧的方向标签）。工作线程内调用。
    using SessionHandler = std::function<void(const std::string& sid,
                                              bool initiator)>;

    explicit SwarmRelayClient(Config cfg);
    ~SwarmRelayClient();

    SwarmRelayClient(const SwarmRelayClient&) = delete;
    SwarmRelayClient& operator=(const SwarmRelayClient&) = delete;

    void set_accept_policy(AcceptPolicy policy);
    void set_message_handler(MessageHandler handler);
    void set_closed_handler(ClosedHandler handler);
    void set_session_handler(SessionHandler handler);

    // 连接 + IDENT 绑定（阻塞限时）；false = 连接失败/签名被拒
    bool start();
    void stop();
    bool connected() const { return connected_.load(); }
    // 本端身份（fingerprint(pubkey_der)）；未 start 亦可得
    std::string node_id() const;

    // 发起会话：阻塞至 OPENED 激活；失败/超时返回空串
    std::string open_session(const std::string& to_node);

    // AEAD 封帧发送；sid 未激活或连接已断返回 false
    bool send(const std::string& sid, const std::string& plaintext);

    // 本端主动拆除（CLOSE 发送 + 本地摘表；closed 回调不重入）
    void close_session(const std::string& sid,
                       const std::string& reason = kRelayCloseReasonClosed);

    std::size_t active_sessions();

    // 激活会话的密钥快照（同进程信任边界内的通道选择器复用——直连 UDP
    // 帧与 relay 帧同密钥同方向标签，nonce 唯一性由计数器保证）；
    // sid 非激活返回空
    std::vector<std::uint8_t> session_key(const std::string& sid);
    // 激活会话的本端方向标签（0x01 发起 / 0x02 接受）；sid 无效返回 0
    std::uint8_t session_direction(const std::string& sid);

private:
    struct RelaySession {
        std::string sid;
        bool initiator = false;
        bool active = false;             // 接受端：OPENED 回执后才置真
        std::vector<std::uint8_t> key;   // 32B AES-256-GCM 会话密钥
        std::uint8_t send_dir = kRelayDirInitiatorToAcceptor;
        std::uint8_t recv_dir = kRelayDirAcceptorToInitiator;
        std::uint64_t send_counter = 0;
        std::uint64_t recv_counter = 0;  // 期望的下一帧计数（顺序语义）
    };

    // ---- 传输（与 SwarmWsSubscriber 同姿态，无重连循环）----
    int connect_once(std::string* error);
    bool send_ws_frame(std::uint8_t opcode, const std::string& payload);
    void send_relay_frame(const RelayFrame& frame);
    void recv_loop(int fd);
    void handle_binary(const std::string& payload);
    void handle_ident_ack(const std::string& payload);
    void handle_offer(const std::string& payload);
    void handle_opened(const std::string& payload);
    void handle_opened_ack(const std::string& payload);
    void handle_data(const RelayFrame& frame);
    void handle_close(const RelayFrame& frame);
    // 锁内摘表助手（不回调——(sid, reason) 通知由调用方解锁后派发，
    // 防回调重入本类公有方法造成的递归锁死锁）
    void finish_session(const std::string& sid);

    // 密码学动作（worker 与调用方线程都会进：send 在调用方线程）
    bool seal_and_send(RelaySession& session, const std::string& plaintext);
    std::string open_session_internal(const std::string& to_node);

    Config cfg_;
    std::string node_id_;
    AcceptPolicy accept_policy_;    // start 前设置；worker 只读
    MessageHandler message_handler_;
    ClosedHandler closed_handler_;
    SessionHandler session_handler_;

    std::mutex mutex_;               // sessions_ / pending_open_ / fd / ident
    std::condition_variable cv_;
    std::map<std::string, RelaySession> sessions_;
    // open_session 在途：from = 目标 node，to = 结果 sid（空 = 失败）；
    // 私钥只存本进程（OPENED 回执到达即派生并清空）
    bool open_inflight_ = false;
    std::string open_from_;
    std::string open_result_;
    std::vector<std::uint8_t> open_x25519_priv_;
    bool ident_done_ = false;
    bool ident_ok_ = false;
    int fd_ = -1;

    std::thread worker_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> running_{false};
};

}  // namespace falcon::swarm
