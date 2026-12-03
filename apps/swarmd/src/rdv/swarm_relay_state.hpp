#pragma once

// ============================================================================
// SwarmRelayState：relay 中继会话状态（DDC-003，
// docs/design/swarm-relay-forwarding.md §2-§6）
//
// 会话表（PENDING/ACTIVE）+ 连接绑定表 + 计数器 + 超时清扫 + 按会话限速。
// 与 SwarmRendezvousState 同纪律：单把 mutex、公开方法显式接收
// steady_clock::time_point（状态类零时钟依赖）、无 socket——拆除动作以
// RelayTeardown 列表随返回值带出，由传输层锁外派发 CLOSE（锁内绝不触网）。
//
// 零知识边界：状态层只见 node_id/sid/字节数等路由元数据；DATA 载荷对
// 本类是字节计数，不进内存结构（转发直连 fd→fd）。
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "swarm_rate_limiter.hpp"

namespace falcon::swarm {

enum class RelaySessionState {
    kPending,  // OPEN 已受理，等待 ACCEPT
    kActive,   // OPENED 已派发，双向 DATA 可转发
};

struct RelaySessionInfo {
    std::string sid;
    std::string initiator;
    std::string acceptor;
    RelaySessionState state = RelaySessionState::kPending;
    std::chrono::steady_clock::time_point created_at{};  // OPEN 受理时刻
    std::chrono::steady_clock::time_point last_activity{};  // 最近 DATA/ACTIVE
    uint64_t bytes_a2b = 0;
    uint64_t bytes_b2a = 0;
};

// 拆除派发单：锁外对 fd >= 0 的一端发 CLOSE{sid, reason}（本端已消失时
// fd 为 -1，跳过）
struct RelayTeardown {
    std::string sid;
    std::string reason;
    int initiator_fd = -1;
    int acceptor_fd = -1;
};

struct SwarmRelayConfig {
    std::size_t max_sessions = 256;                // 会话并发上限（PENDING+ACTIVE）
    std::chrono::seconds idle_timeout{120};        // DATA 空闲回收
    std::chrono::seconds offer_ttl{60};            // PENDING 过期
    std::size_t max_frame_bytes = 256 * 1024;      // 单帧上限（endpoint 用）
    std::chrono::seconds send_timeout{10};         // 转发写超时（endpoint 用）
    std::size_t rate_frames_per_sec = 0;           // 按会话 DATA 限速；0=不限
};

class SwarmRelayState {
public:
    using Clock = std::chrono::steady_clock;

    // is_registered：IDENT 绑定时的 rdv 注册态门（防匿名白嫖带宽）；
    // 由 server 装配时注入 SwarmRendezvousState 的查询回调
    SwarmRelayState(SwarmRelayConfig cfg,
                    std::function<bool(const std::string&)> is_registered);

    SwarmRelayState(const SwarmRelayState&) = delete;
    SwarmRelayState& operator=(const SwarmRelayState&) = delete;

    // ---- 连接绑定（IDENT；一连接一身份）------------------------------------

    enum class BindError {
        kOk,
        kFdBusy,        // 该连接已绑定过（IDENT 重复）
        kNodeBusy,      // 该身份已持另一条连接
        kNotRegistered,  // node_id 无活跃 rdv 会话
        kBadIdentity,   // node_id/pubkey 形状非法
    };
    // endpoint 已先过指纹自洽门（node_id == fingerprint(pubkey)）与验签；
    // pubkey_hex 存留供 OPEN/ACCEPT 验签取用
    BindError bind_connection(int fd, const std::string& node_id,
                              const std::string& pubkey_hex);

    // 连接断开：摘绑定 + 级联拆除该身份名下会话（对端 CLOSE "closed"）
    std::vector<RelayTeardown> unbind_connection(int fd);

    // 路由查表（endpoint 转发/派发用）；未绑定返回 -1 / 空
    int fd_of_node(const std::string& node_id);
    std::string node_of_fd(int fd);
    std::string pubkey_of_fd(int fd);

    // ---- 会话生命周期 ------------------------------------------------------

    enum class OpenError {
        kOk,
        kInitiatorUnbound,
        kTargetOffline,  // 目标未持 IDENT 绑定的 relay 连接
        kMaxSessions,
    };
    // 受理 OPEN：建 PENDING 会话（sid 服务端签发）
    OpenError create_pending(const std::string& initiator,
                             const std::string& to, Clock::time_point now,
                             std::string& out_sid);

    // 受理 ACCEPT：PENDING → ACTIVE；sid 未知/角色不符/已 ACTIVE 返回 false
    bool confirm_pending(const std::string& sid, const std::string& acceptor);

    // DATA 帧记账 + 路由：校验 ACTIVE 与成员身份，刷新 last_activity、
    // 累计方向字节、限速判定，一次锁内完成。out_peer_fd = 对端连接 fd。
    enum class DataResult {
        kOk,
        kUnknownSession,
        kNotMember,
        kNotActive,
        kRateLimited,
    };
    DataResult record_data(const std::string& sid, const std::string& sender,
                           std::size_t bytes, Clock::time_point now,
                           int& out_peer_fd);

    // 显式 CLOSE（任一端发起）：拆除 + 计数 total_closed，对端派发单带出
    std::optional<RelayTeardown> close_session(const std::string& sid,
                                               const std::string& reason,
                                               const std::string& by_node);

    // 拥塞拆除（转发写超时）：congestion_teardowns 计数 + 对端派发单
    std::optional<RelayTeardown> teardown_congestion(const std::string& sid);

    // 静默丢弃（OFFER/OPENED 投递失败等对端已消失的竞态）：无派发无计数
    void discard_session(const std::string& sid);

    // 周期清扫：ACTIVE 空闲超时 → CLOSE "idle" 双端（idle_reclaims 计数）；
    // PENDING 过 offer_ttl → 静默回收（客户端侧超时兜底，不发 CLOSE）
    std::vector<RelayTeardown> sweep(Clock::time_point now);

    // ---- 可观测 ------------------------------------------------------------
    void note_auth_rejection();
    std::size_t active_sessions();
    // 单会话查询（endpoint 投递 OPENED 时取双方指纹）；未知 sid 返回 false
    bool session_info(const std::string& sid, RelaySessionInfo& out);
    std::size_t max_frame_bytes() const { return cfg_.max_frame_bytes; }
    std::chrono::seconds send_timeout() const { return cfg_.send_timeout; }
    // §6 relayStatus 形状（Bearer 门信令面方法的结果体）
    nlohmann::json status_json(Clock::time_point now);

private:
    // 锁内助手：拆除会话并组装派发单（调用方持锁）
    void erase_session_locked(const std::string& sid, const std::string& reason,
                              std::vector<RelayTeardown>& out,
                              bool count_closed);

    SwarmRelayConfig cfg_;
    std::function<bool(const std::string&)> is_registered_;

    // 按会话 DATA 限速（key = sid；window 固定 1s）
    SwarmRateLimiter rate_limiter_;

    // IDENT 绑定的连接（fd → 身份 + 公钥；公钥供 OPEN/ACCEPT 验签）
    struct BoundConn {
        std::string node_id;
        std::string pubkey_hex;
    };

    mutable std::mutex mutex_;
    std::map<int, BoundConn> conns_;                    // 连接 → 绑定
    std::map<std::string, int> node_to_fd_;             // 身份 → 连接
    std::map<std::string, RelaySessionInfo> sessions_;  // sid → 会话

    uint64_t total_opened_ = 0;
    uint64_t total_closed_ = 0;
    uint64_t bytes_a2b_ = 0;
    uint64_t bytes_b2a_ = 0;
    uint64_t congestion_teardowns_ = 0;
    uint64_t idle_reclaims_ = 0;
    uint64_t auth_rejections_ = 0;
};

}  // namespace falcon::swarm
