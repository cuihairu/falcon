/**
 * @file device_attestation_verifier.hpp
 * @brief daemon 设备声明验签器（todo ACC-SRV-006）：本地验签证明「请求方
 *        持有声明公钥的私钥」，再由账号服务 lookup 权威判定该设备是否
 *        bound 且归属哪个账号；验签器据此确认请求方自报的设备身份。
 *
 * 流程（§3.3）：
 *   1. 声明携带设备签名公钥与指纹 → 指纹必须由该公钥算出；
 *   2. 签声明 = Ed25519(sha256(nonce))，nonce 只能被一份声明消费
 *      （重放拒绝）；账号服务 attest challenge 为单记录一次性，daemon
 *      门不做「服务端签发再取回」，改为本地重放表；
 *   3. 登记集判 bound（生产形态 = 公钥自洽即身份，`from_core` 装配）；
 *   4. 可选 DeviceLookup 向账号服务查「该指纹是否 bound」——非 bound
 *      结论负缓存 30s（解绑 → 门失权上限时延），kInconclusive 不缓存。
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
#include <unordered_map>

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
    /// 一次性 nonce（§3.3 签发格式；本地重放表去重）
    std::string nonce;
    /// Ed25519 签名 base64url（64 字节原文编码），签 sha256(nonce)
    std::string signature_b64url;
};

/// 账号服务 lookup 判定（服务间设备归属查询）
enum class DeviceLookupVerdict {
    /// 已绑定当前在用
    kBound,
    /// 账号服务无此设备
    kUnregistered,
    /// 无法判定（网络/5xx/令牌错）；不作结论
    kInconclusive,
};

/// 按指纹查绑定的接缝（生产 = HTTP 调 accountd lookup，见
/// device_attestation_http.cpp；测试注入替身）
using DeviceLookup = std::function<DeviceLookupVerdict(const std::string&)>;

/// 声明指纹 → daemon 授权表键（指纹补零到 64 hex）
using DaemonFingerprintMap = std::function<std::string(const std::string&)>;

/// 生产映射：32 hex 指纹 + 32 个 '0'
DaemonFingerprintMap account_fingerprint_to_daemon_id();

class DeviceAttestationVerifier
{
public:
    /// @param registry 已绑定设备登记集
    /// @param max_seen_nonces 已成功消费 nonce 的保留条数（防重放）
    /// @param to_daemon_id 指纹 → 授权表键（缺省 = 指纹原样）
    DeviceAttestationVerifier(std::shared_ptr<AttestedDeviceRegistry> registry,
                              std::size_t max_seen_nonces = 4096,
                              DaemonFingerprintMap to_daemon_id = {});

    /// 仅本地验签（不看账号服务）。线程安全，供 RPC 线程调用。
    std::optional<AttestedDevice> verify(const DeviceClaim& claim);

    /// 本地验签 + 账号服务 lookup 判定。@p lookup 为空时退化为 verify()。
    std::optional<AttestedDevice> verify_with_account(const DeviceClaim& claim,
                                                      const DeviceLookup& lookup);

private:
    void remember_verdict(const std::string& fingerprint,
                          DeviceLookupVerdict verdict);
    std::optional<DeviceLookupVerdict> cached_verdict(
        const std::string& fingerprint);

    std::shared_ptr<AttestedDeviceRegistry> registry_;
    const std::size_t max_seen_nonces_;
    DaemonFingerprintMap to_daemon_id_;
    std::mutex nonce_mutex_;
    std::deque<std::string> seen_nonces_;
    std::mutex verdict_mutex_;
    std::unordered_map<std::string,
                       std::pair<DeviceLookupVerdict, std::int64_t>>
        verdicts_;
};

} // namespace falcon::accountd
