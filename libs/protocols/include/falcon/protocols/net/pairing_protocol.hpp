/**
 * @file pairing_protocol.hpp
 * @brief One-time-code pairing orchestration over SPAKE2 + Ed25519 identity
 *        exchange (DDC-004)
 * @author Falcon Team
 * @date 2026-12-04
 *
 * 一次性码配对编排（docs/design/device-direct-connection.md §6）：SPAKE2
 * 密钥确认之后交换 Ed25519 设备身份（签名绑定转录哈希，跨会话重放身份
 * 帧验签即失败），最终产出会话密钥 + 对端公钥。传输无关——本模块只产/
 * 收字节帧，调用方负责投递（回环测试、RPC、DDC 信令信道皆可）。
 *
 * 帧格式：[type: u8][version: u8][payload]。序（RFC 9382 §3.1 + 身份交换）：
 *   pA(0x01) → pB(0x02) → cA(0x03) → cB(0x04) → identityA(0x05)
 *   → identityB(0x06)；任何失败一方回 abort(0x07)。
 *
 * 一次性码语义（错误/过期/重放码全失败）：
 *   - 双方以归一化后的码作为 SPAKE2 口令——错码 = 确认 MAC 失败；
 *   - PairingExchange 自带交换截止时刻（超时 = kExpired）；
 *   - PairingCodeBoard（应答侧）管码窗：签发 → 准入 → 成功即消费
 *     （单次使用，重放 = kAlreadyUsed）→ 失败计次（锁定防在线爆破）。
 *
 * 线程安全：单个 PairingExchange / PairingCodeBoard 非线程安全——同一
 * 交换的帧应来自单一对端；daemon 侧由既有服务互斥串行化。
 */

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "falcon/protocols/net/device_id.hpp"

namespace falcon::net {

/// Wire protocol version byte (bumped on incompatible changes)
inline constexpr uint8_t kPairingProtocolVersion = 1;

/// 帧类型（见文件头注释）
inline constexpr uint8_t kFramePA = 0x01;
inline constexpr uint8_t kFramePB = 0x02;
inline constexpr uint8_t kFrameConfirmA = 0x03;
inline constexpr uint8_t kFrameConfirmB = 0x04;
inline constexpr uint8_t kFrameIdentityA = 0x05;
inline constexpr uint8_t kFrameIdentityB = 0x06;
inline constexpr uint8_t kFrameAbort = 0x07;

/// identity 帧载荷：Ed25519 公钥(32) + 签名(64)
inline constexpr std::size_t kPairingIdentityPayloadBytes = kDeviceIdBytes + 64;
/// 配对产出的会话密钥长度（HKDF-SHA256）
inline constexpr std::size_t kPairingSessionKeyBytes = 32;

/// 错误分类（RPC 层按此映射可读原因——DDC-005「错误原因能从 RPC 返回」）
enum class PairingError {
    kOk = 0,
    // ---- code board（码窗策略）----
    /// 码清洗后为空
    kBadCodeFormat,
    /// 码从未签发
    kNoLiveSession,
    /// 码窗已过期（或交换超过截止时刻）
    kExpired,
    /// 码已被消费（单次使用；重放码）
    kAlreadyUsed,
    /// 失败次数超限，码窗锁定
    kAttemptsExhausted,
    // ---- exchange（协议交换）----
    /// 对端主动 abort
    kAbortedByPeer,
    /// 未知帧类型 / 载荷长度不符
    kBadFrame,
    /// 协议版本不匹配
    kBadVersion,
    /// 帧类型合法但当前状态不期望（顺序错 / 帧重放）
    kWrongState,
    /// 终态之后仍收到帧（会话已消费）
    kReplay,
    /// 对端 share 不是合法 P-256 点
    kInvalidPoint,
    /// 共享点塌缩（RFC 9382 §3.2 abort）
    kIdentitySharedSecret,
    /// 密钥确认失败——双方密钥不一致（错码 / share 被篡改）
    kConfirmationFailed,
    /// 对端身份签名校验失败（伪造 / 跨会话重放）
    kIdentityRejected,
    /// OpenSSL 原语失败
    kCrypto,
};

/// 返回码错误的人类可读原因（日志 / RPC message 用，英文短句）
std::string pairing_error_message(PairingError error);

/// Ed25519 身份密钥对（DeviceIdentity 的配对面视图）
struct PairingIdentityKey {
    std::array<uint8_t, kDeviceIdBytes> public_key{};
    std::array<uint8_t, kDeviceSecretBytes> secret_key{};
};

/// 一次交换的终局（poll 出口；失败与完成都是终局）
struct PairingResult {
    bool completed = false;
    PairingError error = PairingError::kOk;
    /// HKDF(Ke, "falcon/pairing/v1/session-key")，32 字节
    std::array<uint8_t, kPairingSessionKeyBytes> session_key{};
    /// 对端 Ed25519 公钥（completed 时有定义）
    std::array<uint8_t, kDeviceIdBytes> peer_public_key{};
};

/// 归一化手输码：大写 + 剔除非字母数字（容忍小写 / 漏杠 / 空格）。
/// 清洗后为空返回空串。
std::string normalize_pairing_code(const std::string& typed);

/**
 * @brief 应答侧码窗策略（一次性码的准入 / 消费 / 计次 / 过期）。
 *
 * 码本体由调用方签发（daemon 用自己的 FLCN-XXXXX-XXXXX 生成器），本类
 * 只管策略：单次使用、时限、失败锁定。admit 在任何协议帧存在之前运行，
 * 消费后 / 过期 / 锁定的码不再进入交换。
 */
class PairingCodeBoard {
public:
    struct Policy {
        /// 码窗时长（秒）
        int ttl_seconds = 120;
        /// 同一码窗内允许的协议级失败次数（防在线猜测；成功路径不计）
        int max_attempts = 3;
    };

    /// 默认策略 + 系统时钟
    PairingCodeBoard();

    /// @param policy 码窗策略
    /// @param now epoch 秒时钟源（测试注入；空 = 系统时钟）
    explicit PairingCodeBoard(Policy policy, std::function<std::int64_t()> now = {});

    /// 签发（登记）一个码窗；同码重发刷新时限
    void issue(const std::string& code);

    /**
     * @brief 准入：归一化并核对码窗状态。返回归一化码（交换口令）。
     *        未签发 / 已消费 / 过期 / 锁定分别返回对应错误。
     */
    PairingError admit(const std::string& typed, std::string& normalized_out) const;

    /// 消费（配对成功后调用；此后 admit 恒 kAlreadyUsed）
    void consume(const std::string& normalized);

    /// 登记一次协议级失败（交换失败后调用；超限即锁定）
    void register_failure(const std::string& normalized);

    /// 码窗当前是否准入（诊断用，不产生副作用）
    bool is_live(const std::string& normalized) const;

private:
    struct Window {
        std::int64_t expires_at = 0;
        bool used = false;
        int failed_attempts = 0;
    };
    Policy policy_;
    std::function<std::int64_t()> now_;
    std::vector<std::pair<std::string, Window>> windows_;
};

/**
 * @brief 一次配对交换（单侧）。事件驱动：start() 取首批待发帧，
 *        feed() 投入一帧并取回应发帧，poll() 读终局。
 */
class PairingExchange {
public:
    struct Config {
        /// 归一化后的一次性码（SPAKE2 口令；两边一致才能确认通过）
        std::string code;
        /// 本端 Ed25519 身份（签名 identity 帧）
        PairingIdentityKey identity;
        /// 交换截止时长（秒，自构造时刻起算）
        int ttl_seconds = 120;
        /// epoch 秒时钟源（测试注入；空 = 系统时钟）
        std::function<std::int64_t()> now;
    };

    ~PairingExchange();

    PairingExchange(const PairingExchange&) = delete;
    PairingExchange& operator=(const PairingExchange&) = delete;

    /// 发起侧（pA 先行，用 M）。构造失败（OpenSSL 失败 / 空码）返回
    /// nullptr 并填 @p err。
    static std::unique_ptr<PairingExchange> initiator(const Config& config,
                                                      PairingError* err);

    /// 应答侧（pA 到达后才出帧，用 N）。
    static std::unique_ptr<PairingExchange> responder(const Config& config,
                                                      PairingError* err);

    /// 首批待发帧（发起侧 = [pA]；应答侧 = {}）。超时态返回 {} 并落败。
    std::vector<std::vector<uint8_t>> start();

    /**
     * @brief 投入一帧线上字节，取回 0..2 个待发帧（含失败时的 abort）。
     *        任何协议违规都会落败（终局可经 poll 读取）。
     */
    std::vector<std::vector<uint8_t>> feed(const std::vector<uint8_t>& wire);

    /// 终局（粘性：终态后重复读同一结果；未终局返回 status=false + kOk）
    PairingResult poll() const;

    /// 是否已终局（完成或失败）
    bool is_finished() const;

    /// 调用方主动放弃时的告别帧（幂等；完成/失败后返回空）
    std::vector<std::vector<uint8_t>> abort_frame();

private:
    PairingExchange(); // pimpl: defined in the .cpp where Impl is complete
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace falcon::net
