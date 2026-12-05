/**
 * @file peer_punch.hpp
 * @brief UDP hole-punch session facade (iroh-style simultaneous open)
 * @author Falcon Team
 * @date 2026-12-02
 *
 * 设计（docs/design/device-direct-connection.md §2/§5）：直连优先——
 * 双端同时向对方的候选地址发 UDP 探测，两侧 NAT 为回包保留映射，
 * 打通后这条 4 元组升级为直连路径；失败（对称 NAT/企业防火墙）时
 * 调用方回落中继。UPnP/NAT-PMP 映射（port_mapper）是打洞前的第三条
 * 候选路径来源。
 *
 * 接缝风格与 port_mapper 完全同构：
 *   - ITransportHooks：socket 接缝（生产=真 UDP socket；测试=内存
 *     假 socket，可编程丢包/延迟/双 NAT 形态）
 *   - 按序策略：先试直发候选（同一 LAN 常直通），再双端同时探测
 *   - RAII：PunchSession 析构关 socket，绝不阻塞
 *
 * 本模块只负责「把 UDP 通路打通」；其上的 DTLS/业务帧属于 DDC-002
 * 后续批次（libdatachannel 引入）。
 */

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <falcon/protocols/net/port_mapper.hpp>

namespace falcon::net {

/// 一个候选地址（IPv4 点分 + 端口；IPv6 后续批扩展）
struct PunchEndpoint {
    std::string ip;
    uint16_t port = 0;
};

bool operator==(const PunchEndpoint& a, const PunchEndpoint& b);

/// 探测路径上的一跳（发送/接收），测试假 socket 与日志共用
struct PunchFrame {
    PunchEndpoint from;
    PunchEndpoint to;
    /// 探测载荷：magic + 8 字节会话 id + 序号（本模块自定义，非线协议承诺）
    std::vector<uint8_t> payload;
};

/// 一次打洞会话的最终结果
enum class PunchOutcome {
    kNone = 0,
    /// 直连建立：双方在 direct_path 上互见探测回包
    kDirect,
    /// 超时未通——调用方回落中继
    kFailed,
};

struct PunchResult {
    PunchOutcome outcome = PunchOutcome::kNone;
    /// kDirect 时有定义：打通的远端地址
    PunchEndpoint remote;
    /// kDirect 时有定义：本端被对方打到的地址（NAT 外侧映射，日志用）
    PunchEndpoint local_reflected;
    /// 尝试轮数与发出探测数（direct/relay 实测统计口径）
    int rounds = 0;
    int probes_sent = 0;
    /// 失败原因（kFailed 时人类可读）
    std::string error;
};

/**
 * @brief socket 接缝。生产实现包真 UDP socket；测试注入内存网络。
 *
 * 实现方约定：
 *   - send_to 有界阻塞（实现方自带超时），失败返回 false
 *   - try_recv 非阻塞：无包返回 false
 *   - local_endpoint 返回本端绑定的 ip:port（端口 0=系统分配后回填）
 */
class ITransportHooks {
public:
    virtual ~ITransportHooks() = default;
    virtual bool send_to(const PunchEndpoint& to, const std::vector<uint8_t>& payload) = 0;
    virtual bool try_recv(PunchEndpoint& from, std::vector<uint8_t>& payload) = 0;
    virtual PunchEndpoint local_endpoint() const = 0;
};

/// 打洞参数（有界：总时长硬顶，绝不无限等）
struct PunchConfig {
    /// 同时探测轮数（iroh 口径：少量多轮优于单轮大爆发）
    int max_rounds = 6;
    /// 每轮每候选探测数
    int probes_per_candidate = 3;
    /// 每轮间隔毫秒
    int round_interval_ms = 250;
    /// 总超时毫秒（硬顶，超过即 kFailed）
    int total_timeout_ms = 8000;
};

/**
 * @brief 打洞会话（RAII）。
 *
 * 用法：两端各自构造 PunchSession（自己的 socket hooks），互換候选
 * 列表（经配对信道/中继，属上层职责），然后各自调 punch()——
 * 同时性由「双方都在 total_timeout 窗口内发探测」保证。
 */
class PunchSession {
public:
    PunchSession(const PunchConfig& config,
                 std::unique_ptr<ITransportHooks> hooks,
                 std::string session_id);
    PunchSession(PunchSession&& other) noexcept;
    PunchSession& operator=(PunchSession&& other) noexcept;
    PunchSession(const PunchSession&) = delete;
    PunchSession& operator=(const PunchSession&) = delete;
    ~PunchSession();

    /**
     * @brief 对 peer_candidates 执行打洞（阻塞，至多 total_timeout_ms）。
     *
     * 策略：第 0 轮直发（LAN 场景常直通）；此后每轮向全部候选各发
     * probes_per_candidate 个探测并顺带收包；收到本会话 magic 的合法
     * 回包即宣告 kDirect。失败返回 kFailed + error。
     */
    PunchResult punch(const std::vector<PunchEndpoint>& peer_candidates);

    /// 本端绑定地址（socket 分配端口后有效）
    PunchEndpoint local_endpoint() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/* ------------------------------------------------------------------ */
/* 纯函数面（测试直驱；无 socket）                                      */
/* ------------------------------------------------------------------ */

/// 探测载荷构造：magic("FPN1") + 会话 id(8B) + 轮序号(4B)
std::vector<uint8_t> make_probe_payload(const std::string& session_id, int round);

/// 载荷合法性：magic 匹配且会话 id 一致；合法时解出轮序号
bool parse_probe_payload(const std::vector<uint8_t>& payload,
                         const std::string& session_id,
                         int& round_out);

/// 候选列表规范化：去重、剔除 0.0.0.0/127.x/169.254.x 非候选段、排序
/// （跨多文件/多来源候选合并前的清洗步，实测统计口径一致）
std::vector<PunchEndpoint> normalize_candidates(const std::vector<PunchEndpoint>& in);

/// 生产 UDP hooks 工厂（绑定 ip:port；port=0 系统分配）。
/// 返回 nullptr = 本平台 socket 初始化失败（调用方走中继）。
std::unique_ptr<ITransportHooks> make_udp_hooks(const std::string& bind_ip, uint16_t bind_port);

/**
 * @brief 打洞前的端口映射步（todo DDC-002a）。
 *
 * 尝试把打洞 socket 的本地端口经网关（UPnP IGD / NAT-PMP）映射到
 * 外侧，成功时返回可交换的公网候选——上层把它并入本端候选集再互换；
 * 网关不可达 / 映射失败 / 网关未报告外部地址（候选不完整，拿着也是
 * 空指针）返回 std::nullopt，此时无用映射已当场释放，不会留悬挂租约。
 *
 * lease 无论成败都带回：成功时析构或显式 release() 即删除映射
 * （「退出后清理映射」的语义收口）；失败时为 invalid 句柄。
 * 期望外部端口按 aria2 姿态传 0（=退化为本端口，IGD 普遍拒绝任意
 * 端口分配）；协议固定 UDP（打洞面）。
 */
std::optional<PunchEndpoint> map_local_port_for_punch(PortMapper& mapper,
                                                      uint16_t local_port,
                                                      PortMapping& lease);

} // namespace falcon::net
