/**
 * @file device_claim_verifier.hpp
 * @brief 设备声明验签链（todo ACC-SRV-006）：线上编码 → 字段 → 强身份
 *        验签，一次调用给出「请求方是否持有一台已绑定设备」。
 *
 * 装配方（daemon 门 / 进程内引擎直连）给出已绑定设备登记集与可选的
 * 账号服务 lookup；生产装配用 from_core() 一行接线。
 *
 * @author Falcon Team
 * @date 2025-12-27
 */

#pragma once

#include "falcon/accountd/device_attestation_verifier.hpp"
#include "falcon/accountd/device_claim_wire.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace falcon::accountd {

/// 一条已验签的请求调用身份
struct VerifiedCaller {
    /// 验签后的设备指纹
    std::string fingerprint;
    /// 验签后的设备 id：声明自报 device_id 与指纹互绑（规范形态 =
    /// 指纹 + 32 个 '0'，即 daemon 本地设备身份）
    std::string device_id;
    std::string user_falcon_id;
};

/// lookup HTTP 客户端（device_attestation_http.cpp，只依赖 libcurl）：
/// `POST <base_url>/api/v1/devices/lookup` 带服务令牌；200 bound /
/// 404 查无 / 其余（含令牌错、限频、网络失败）无结论
DeviceLookup make_http_device_lookup(std::string base_url,
                                     std::string service_token,
                                     long timeout_ms);

class DeviceClaimVerifier
{
public:
    /// 仅本地验签（登记集判 bound）
    explicit DeviceClaimVerifier(std::shared_ptr<AttestedDeviceRegistry> registry);

    /// 本地验签 + 账号服务 lookup 判定 bound
    DeviceClaimVerifier(std::shared_ptr<AttestedDeviceRegistry> registry,
                        DeviceLookup lookup,
                        DaemonFingerprintMap to_daemon_id = {});

    /// 生产装配（ACC-SRV-006）：公钥即身份 + 服务令牌 lookup
    /// `POST <account_base_url>/api/v1/devices/lookup`；身份 id = 指纹 +
    /// 32 个 '0'（daemon 本地设备身份形态）
    ///
    /// @param timeout_ms HTTP 超时（毫秒）
    static std::unique_ptr<DeviceClaimVerifier> from_core(
        const std::string& account_base_url, const std::string& service_token,
        long timeout_ms = 3000);

    /// @param claim_header `X-Falcon-Device` 头值（或 WS 握手同头）
    /// @return 验签通过返回调用者；旧自报值 / 格式错 / 未绑定 / 验签失败
    ///         一律 nullopt。线程安全。
    std::optional<VerifiedCaller> verify_header(
        const std::string& claim_header);

private:
    std::shared_ptr<AttestedDeviceRegistry> registry_;
    DeviceLookup lookup_;
    DeviceAttestationVerifier verifier_;
};

} // namespace falcon::accountd
