/**
 * @file device_channel.hpp
 * @brief 设备间加密数据通道会话（DDC-002b：libdatachannel DTLS + datachannel）
 * @author Falcon Team
 * @date 2026-12-05
 *
 * 设计（docs/design/device-direct-connection.md §6）：打洞（peer_punch）
 * 打通 UDP 通路后，会话在其上建立 DTLS 加密的数据通道。验收「已认证」
 * 的锚分两段拼起来：
 *   - 证书 ↔ SDP 指纹：libdatachannel 内部在 DTLS 握手时核对，不一致
 *     连接直接失败；
 *   - SDP 指纹 ↔ 配对设备身份：本模块把协商出的对端指纹与
 *     expected_peer_fingerprint（配对/设备组面登记值）核对，不一致会话
 *     作废（kFingerprintMismatch）。两段都过才算「对端=配对的那台设备」。
 * expected 留空 = 只加密不认证（仅限模块级无配对场景；生产必须填写）。
 *
 * 接缝：
 *   - ISignalingChannel：信令缝（生产=已认证信令信道 DDC-003a；测试=
 *     进程内交汇点）。双向各两类消息：完整 SDP 描述（offer/answer）与
 *     ICE 候选行（libdatachannel 候选走 trickle 单发，不嵌描述）；本端
 *     post 自己的，wait 收对方的（任意类型，按到达序）。
 *   - 模块不感知候选来源：ICE 由 libdatachannel 自主执行（生产中候选
 *     经信令互换、打洞预开的 NAT 映射让 ICE 检查走通；回环场景 host
 *     候选直通）。
 *
 * 有界：连接与收包各带硬顶超时，绝不无限等；RAII 析构关通道（先关
 * datachannel 再关 PeerConnection 再清回调——libdatachannel 回调线程
 * 存活期要求此序）；fail 面只关 datachannel 不关 PeerConnection（其
 * close() 同步回调会重入会话锁，pc 关闭统一收敛到析构面）。
 */

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace falcon::net {

/// 会话失败原因（open()/wait_message() 的 false 伴随 error()）
enum class ChannelFailure {
    kNone = 0,
    /// 信令/描述处理失败：远端描述或候选处理抛异常（协议面损坏）
    kExchangeFailed,
    /// 建连硬顶超时（信令静默/对端不在线/ICE+DTLS 不收敛，配置见
    /// DeviceChannelConfig）
    kTimeout,
    /// 协商指纹与登记值不一致——会话作废，不得收发任何业务帧
    kFingerprintMismatch,
    /// 已建立后通道被远端或本地关闭
    kClosed,
};

/// 信令缝消息：描述与候选二选一非空（两类可交错到达，wait 按序取）
struct SignalingMessage {
    /// 完整 SDP 描述（offer/answer；不含候选）
    std::string sdp;
    /// ICE 候选行（"candidate:..."；mid 由对端按 bundle mid 自行提示）
    std::string candidate;

    bool empty() const { return sdp.empty() && candidate.empty(); }
};

/// SDP 信令缝。实现方约定：
///   - post_* 非阻塞（至少一次投递语义由实现方承担；重复调用幂等）
///   - wait 阻塞至多 timeout_ms；取不到（信令死亡/超时）返回空消息
class ISignalingChannel {
public:
    virtual ~ISignalingChannel() = default;
    virtual void post_description(const std::string& sdp) = 0;
    virtual void post_candidate(const std::string& candidate) = 0;
    virtual SignalingMessage wait(int timeout_ms) = 0;
};

/// 会话参数（有界）
struct DeviceChannelConfig {
    /// 配对/设备组面登记的对端证书指纹（"ab:cd:.." 或裸 hex，大小写/
    /// 冒号不敏感）。空 = 不做身份钉死（只加密不认证，仅限模块级场景；
    /// 生产必须填写，否则 MITM 可替换证书而仅凭 DTLS 不可察觉）。
    std::string expected_peer_fingerprint;
    /// 建连硬顶（含信令互换 + ICE + DTLS 握手）
    int connect_timeout_ms = 10000;
    /// 单条收包硬顶
    int message_timeout_ms = 10000;
};

/**
 * @brief 一条设备间加密数据通道（RAII，阻塞面）。
 *
 * 用法：两端各自构造（initiator 一侧建通道并可首发），各自持有指向
 * 同一信令面的 ISignalingChannel；各线程调 open()——交换描述与候选、
 * ICE 连通、DTLS 完成、指纹核对、通道开。之后 send()/wait_message()
 * 传业务帧。
 */
class DeviceChannelSession {
public:
    /// initiator=true：由本端 createDataChannel（可首发业务帧）；
    /// false：等对端通道并入（onDataChannel）
    DeviceChannelSession(bool initiator, DeviceChannelConfig config);
    ~DeviceChannelSession();
    DeviceChannelSession(const DeviceChannelSession&) = delete;
    DeviceChannelSession& operator=(const DeviceChannelSession&) = delete;

    /**
     * @brief 阻塞有界建连：描述/候选互换 → ICE → DTLS → 指纹核对 → 通道开。
     *
     * 至多 connect_timeout_ms；成功 true。失败 false + error()：
     * 信令静默/对端不在线/建连不收敛超硬顶 = kTimeout；描述或候选
     * 处理异常 = kExchangeFailed；指纹不一致 = kFingerprintMismatch
     * （通道即关）。
     */
    bool open(ISignalingChannel& signaling);

    /// 发一帧文本业务消息；通道未开返回 false
    bool send(const std::string& payload);

    /// 阻塞有界收一帧（至多 message_timeout_ms）；超时/通道关闭 false
    bool wait_message(std::string& payload);

    /// 本端证书指纹（归一化裸 hex 小写；open() 前为空）——生产在配对/
    /// 设备组面登记的就是它
    std::string local_fingerprint() const;

    bool is_open() const;
    ChannelFailure error() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/* ------------------------------------------------------------------ */
/* 纯函数面（测试直驱；无网络）                                         */
/* ------------------------------------------------------------------ */

/// 指纹归一化：去冒号/空白、转小写裸 hex（跨来源比较的统一口径）
std::string normalize_fingerprint(const std::string& fingerprint);

/// 从 SDP 文本提取 a=fingerprint 值并归一化（跳过算法名 token；信令面
/// 登记/核对共用）
std::string fingerprint_from_sdp(const std::string& sdp);

/// 登记值与协商值是否一致（双双归一化后比较）
bool fingerprint_matches(const std::string& attested, const std::string& actual);

} // namespace falcon::net
