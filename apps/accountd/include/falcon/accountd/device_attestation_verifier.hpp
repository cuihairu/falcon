/**
 * @file device_attestation_verifier.hpp
 * @brief daemon 设备声明验签器（todo ACC-SRV-006）：用一个一次性 nonce
 *        向账号服务证明「本机持有已绑定设备的私钥」，验签器据此确认
 *        请求方自报的设备身份。
 *
 * 流程（§3.3 challenge/attest + 本地验签）：
 *   1. 声明携带设备签名公钥与指纹 → 指纹必须由该公钥算出，且登记集
 *      判为已绑定（未绑定/已解绑 ⇒ 无权）；
 *   2. 验签器向账号服务取 nonce（同一规范里服务端签发的原文）；
 *   3. 签声明 = Ed25519(sha256(nonce))，nonce 只能被一份声明消费；
 *   4. 验签器以设备公钥验证声明签名，通过即认该指纹。
 *
 * @author Falcon Team
 * @date 2025-12-27
 */

#pragma once

#include "falcon/accountd/attested_device.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace falcon::accountd {

/// 请求方设备声明（请求头/信封解开后的字段）
struct DeviceClaim {
    /// 设备 id（daemon 授权面里 `X-Falcon-Device` 原有的值形态，如本地
    /// 设备公钥的 base64url）；验签通过前只是自报
    std::string device_id;
    /// 签名公钥 base64url（32 字节原文编码）
    std::string public_key_b64url;
    /// 声明的设备指纹（sha256(公钥) hex 前 32 字符）
    std::string fingerprint;
    /// 一次性 nonce（原文，服务端 §3.3 签发）
    std::string nonce;
    /// Ed25519 签名 base64url（64 字节原文编码），签 sha256(nonce)
    std::string signature_b64url;
};

using NonceIssuer =
    std::function<std::optional<std::string>(const std::string& fingerprint)>;

class DeviceAttestationVerifier
{
public:
    /// @param registry 已绑定设备登记集
    /// @param issue_nonce 向账号服务取一次性 nonce；网络失败返回 nullopt
    /// @param max_seen_nonces 已成功消费 nonce 的保留条数（防重放）
    DeviceAttestationVerifier(std::shared_ptr<AttestedDeviceRegistry> registry,
                              NonceIssuer issue_nonce,
                              std::size_t max_seen_nonces = 4096);

    /// 线程安全（nonce 重放表带锁），供 RPC 线程调用。失败返回 nullopt。
    std::optional<AttestedDevice> verify(const DeviceClaim& claim);

private:
    std::shared_ptr<AttestedDeviceRegistry> registry_;
    NonceIssuer issue_nonce_;
    const std::size_t max_seen_nonces_;
    std::mutex nonce_mutex_;
    std::deque<std::string> seen_nonces_;
};

} // namespace falcon::accountd
