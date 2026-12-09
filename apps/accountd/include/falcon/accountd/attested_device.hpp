/**
 * @file attested_device.hpp
 * @brief 设备强身份规约（todo ACC-SRV-006）：指纹/公钥线上面形、
 *        attest 签名域，以及登记集与判定接口。
 *
 * @author Falcon Team
 * @date 2025-12-27
 */

#pragma once

#include <functional>
#include <optional>
#include <string>

namespace falcon::accountd {

/// 公钥线上面形（signing_pub / x25519_pub 同款）：32 字节原文的
/// base64url 编码
std::string device_public_key_b64url(const std::string& public_key);

/// 公钥线上面形 → 32 字节原文；非 base64url 或长度不符返回 nullopt
std::optional<std::string> decode_device_public_key(const std::string& text);

/// 设备指纹 = sha256(签名公钥 32 字节) 的小写 hex 前 32 字符（§3.3）。
/// 与 accountd 入列时写入 devices.fingerprint 的算法逐字节一致。
std::string device_fingerprint_hex(const std::string& public_key);

/// attest 签名域：sha256(nonce) 的小写 hex 文本（§3.3，ASCII 字节，
/// 客户端对同一文本做 Ed25519 签名）。nonce 为服务端 §3.3 下发的原文。
std::string attest_signing_message(const std::string& nonce);

/// Ed25519 验签（公钥 / 签名各 32 / 64 字节原文）；形状或验签失败均 false。
bool verify_attest_signature(const std::string& public_key,
                             const std::string& signature,
                             const std::string& message);

/// 已登记（attest 通过）的设备条目
struct AttestedDevice {
    /// 签名公钥（32 字节原文，base64url 编码后作 @c public_key 下发）
    std::string public_key;
    /// base64url(sha256(公钥))——与 daemon 本地设备身份的 DeviceIdentity
    /// 公钥同源，消费方据此把声明对回本机设备
    std::string public_key_b64url;
    /// §3.3 GET /api/v1/devices 的 Falcon ID（同账号下唯一锚点）
    std::string user_falcon_id;
    /// 验签后的设备 id：声明指纹经 DeviceClaimVerifier 的 DaemonFingerprintMap
    /// 投影（生产 = 指纹 + 32 个 '0'，64 hex）；自报 device_id 与本值互绑
    std::string device_id;
};

/// 设备登记集接缝：daemon 注入「该指纹当前是否 bound 且归属何处」的
/// 查询（生产 = 账号服务的设备表），测试注入替身。
class AttestedDeviceRegistry
{
public:
    using Lookup = std::function<std::optional<AttestedDevice>(
        const std::string& fingerprint)>;

    /// @param lookup 按指纹查已绑定设备；未知/已解绑返回 nullopt
    explicit AttestedDeviceRegistry(Lookup lookup);

    /// 该指纹当前是否有已绑定设备（不看归属）
    bool is_bound(const std::string& fingerprint) const;

    /// 指纹对应的已绑定设备；未绑定返回 nullopt
    std::optional<AttestedDevice> lookup(const std::string& fingerprint) const;

private:
    Lookup lookup_;
};

} // namespace falcon::accountd
