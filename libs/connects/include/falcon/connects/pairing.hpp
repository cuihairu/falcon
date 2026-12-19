/**
 * @file pairing.hpp
 * @brief 配对与信任建立（DLC-073）
 *
 * 无账号两端通过一次性口令完成互相认证，交换 Ed25519 公钥并派生会话密钥。
 * 口令只用于本地派生 HMAC 密钥，不上线传输；邀请和应答都携带签名与口令
 * 证明，因此错口令、过期邀请、重放邀请/应答都会被拒绝。成功结果由
 * PairingTrustStore 落为显式信任记录——发现或收到报文本身不会授予权限。
 *
 * 本模块只做配对状态机与信任记录，不负责帧投递；调用方可通过 RPC、回环
 * 测试或后续设备通道传递 PairingInvitation / PairingResponse。
 */

#pragma once

#include <falcon/connects/identity.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace falcon::connects {

inline constexpr std::uint32_t kPairingProtocolVersion = 1;
inline constexpr std::size_t kPairingNonceBytes = 16;
inline constexpr std::size_t kPairingProofBytes = 32;
inline constexpr std::size_t kPairingSessionKeyBytes = 32;
inline constexpr std::chrono::milliseconds kPairingDefaultTtl{120000};

/// 配对状态。除 kOk 外均为终态或拒绝原因。
enum class PairingStatus {
    kOk = 0,
    kBadCodeFormat,
    kExpired,
    kAlreadyUsed,
    kConfirmationFailed,
    kIdentityRejected,
    kBadVersion,
    kBadFrame,
    kWrongState,
    kCrypto,
};

std::string pairing_status_message(PairingStatus status);

/// 归一化手输码：保留字母数字并转大写；空结果视为格式错误。
std::string normalize_pairing_code(const std::string& typed);

/// 发起侧邀请：签名证明公钥持有，proof 证明口令知识。
struct PairingInvitation {
    std::uint32_t version = kPairingProtocolVersion;
    std::array<std::uint8_t, kPairingNonceBytes> nonce{};
    std::array<std::uint8_t, kIdentityKeyBytes> initiator_public_key{};
    std::int64_t expires_at_ms = 0;
    std::array<std::uint8_t, kIdentitySignatureBytes> signature{};
    std::array<std::uint8_t, kPairingProofBytes> proof{};
};

/// 应答侧响应：绑定同一 nonce、邀请摘要与应答方公钥。
struct PairingResponse {
    std::uint32_t version = kPairingProtocolVersion;
    std::array<std::uint8_t, kPairingNonceBytes> nonce{};
    std::array<std::uint8_t, kIdentityKeyBytes> initiator_public_key{};
    std::array<std::uint8_t, kIdentityKeyBytes> responder_public_key{};
    std::int64_t expires_at_ms = 0;
    std::array<std::uint8_t, kIdentitySignatureBytes> signature{};
    std::array<std::uint8_t, kPairingProofBytes> proof{};
};

/// 成功配对产物：对端公钥与双方一致的会话密钥。
struct PairingResult {
    std::array<std::uint8_t, kIdentityKeyBytes> peer_public_key{};
    std::array<std::uint8_t, kPairingSessionKeyBytes> session_key{};
};

/**
 * @brief 发起侧：生成邀请并接受唯一一次有效应答。
 * 时钟注入返回 epoch 毫秒；默认使用系统时钟。
 */
class PairingInitiator {
public:
    using Clock = std::function<std::int64_t()>;

    PairingInitiator(DeviceIdentity identity,
                     std::chrono::milliseconds ttl = kPairingDefaultTtl,
                     Clock now = {});

    PairingStatus create_invitation(const std::string& code, PairingInvitation& out);
    PairingStatus complete(const PairingResponse& response, PairingResult& out);

    bool is_pending() const noexcept { return pending_.has_value(); }

private:
    struct Pending {
        std::array<std::uint8_t, kPairingNonceBytes> nonce{};
        std::int64_t expires_at_ms = 0;
        std::array<std::uint8_t, kPairingSessionKeyBytes> key{};
    };

    DeviceIdentity identity_;
    std::chrono::milliseconds ttl_;
    Clock now_;
    std::optional<Pending> pending_;
};

/**
 * @brief 应答侧：校验邀请并生成一次应答。
 * 同一 nonce 只允许成功一次；错口令计次，超限后 nonce 锁定。
 */
class PairingResponder {
public:
    using Clock = std::function<std::int64_t()>;

    explicit PairingResponder(DeviceIdentity identity, Clock now = {});

    PairingStatus respond(const PairingInvitation& invitation,
                          const std::string& code,
                          PairingResponse& out,
                          PairingResult& result);

private:
    struct Attempt {
        std::array<std::uint8_t, kPairingNonceBytes> nonce{};
        int failures = 0;
        bool used = false;
    };

    static constexpr int kMaxAttempts = 3;

    DeviceIdentity identity_;
    Clock now_;
    std::vector<Attempt> attempts_;
};

/**
 * @brief 配对信任库：只在 PairingResult 校验通过后显式记入成员。
 * 本地公钥在构造时即作为可信成员；重复 establish 不会新增记录。
 */
class PairingTrustStore {
public:
    explicit PairingTrustStore(
        std::array<std::uint8_t, kIdentityKeyBytes> local_public_key);
    ~PairingTrustStore();

    PairingTrustStore(PairingTrustStore&&) noexcept;
    PairingTrustStore& operator=(PairingTrustStore&&) noexcept;
    PairingTrustStore(const PairingTrustStore&) = delete;
    PairingTrustStore& operator=(const PairingTrustStore&) = delete;

    bool establish(const PairingResult& result);
    bool is_trusted(
        const std::array<std::uint8_t, kIdentityKeyBytes>& public_key) const;
    std::size_t size() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace falcon::connects
