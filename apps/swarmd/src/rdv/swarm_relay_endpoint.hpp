#pragma once

// ============================================================================
// SwarmRelayEndpoint：/v1/relay 传输端点（DDC-003，
// docs/design/swarm-relay-forwarding.md §2-§6）
//
// server 已完成 HTTP 升级（101 握手 + Bearer 门）后把连接交给本类：
// run_connection 持有该连接直到断开，收 RelayFrame 按类型分派——
//   IDENT  绑定连接身份（指纹自洽 + 验签 + rdv 注册态门）
//   OPEN   验签 → PENDING 会话 → OFFER 转交接受端（签名材料原样透传）
//   ACCEPT 验签 → ACTIVE → OPENED 派发两端
//   DATA   会话校验 + 字节记账 + 同步转发密文（锁外 send + SO_SNDTIMEO，
//          写超时 = 拥塞拆除；无服务端缓冲队列，背压沿 TCP 回传——§4）
//   CLOSE  拆除 + 对端派发
//
// 连接表独立于信令面 ws_clients_（relay 连接不进 onXxx 广播集）；
// 转发用对端连接的发送互斥防并发写交叉。本类不含会话语义——全部在
// SwarmRelayState（单锁 + 注入时钟），本类只做传输与派发。
// ============================================================================

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../common/swarm_relay_proto.hpp"
#include "swarm_relay_state.hpp"

namespace falcon::swarm {

class SwarmRelayEndpoint {
public:
    explicit SwarmRelayEndpoint(SwarmRelayState& state);
    ~SwarmRelayEndpoint();

    SwarmRelayEndpoint(const SwarmRelayEndpoint&) = delete;
    SwarmRelayEndpoint& operator=(const SwarmRelayEndpoint&) = delete;

    // 升级后的连接主循环；返回即连接结束（fd 所有权归调用方 ScopedFd）
    void run_connection(int fd);

    // sweep 拆除单派发（server sweep 线程锁外调用）
    void dispatch_teardowns(const std::vector<RelayTeardown>& teardowns);

    // 停机：shutdown 全部 relay 连接 fd，唤醒阻塞在 recv 的会话线程
    void shutdown_all();

private:
    // 每连接发送互斥（多发起端并发转发同一接受端时防写交叉）
    struct ConnState {
        std::mutex send_mutex;
    };

    enum class SendStatus {
        kOk,
        kCongestion,  // SO_SNDTIMEO 写超时（背压超限 → 拥塞拆除）
        kFail,        // 连接已坏（对端线程自行收尾；转发方 shutdown 唤醒）
    };

    SendStatus send_relay_frame(int fd, const RelayFrame& frame);
    // 拆除单 → 两端 CLOSE 帧（fd < 0 跳过；发送失败 shutdown 唤醒对端线程）
    void dispatch_one(const RelayTeardown& td);
    void deliver_close(int fd, const std::string& sid,
                       const std::string& reason);

    void handle_frame(int fd, const RelayFrame& frame);
    void handle_ident(int fd, const std::string& payload_json);
    void handle_open(int fd, const std::string& payload_json);
    void handle_accept(int fd, const std::string& payload_json);
    void handle_data(int fd, const RelayFrame& frame);
    void handle_close_frame(int fd, const std::string& payload_json);

    SwarmRelayState& state_;

    std::mutex conns_mutex_;
    std::map<int, std::shared_ptr<ConnState>> conns_;
};

}  // namespace falcon::swarm
