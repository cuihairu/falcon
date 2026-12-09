/**
 * @file device_claim_verifier.hpp
 * @brief 设备声明验签链（todo ACC-SRV-006）：线上编码 → 字段 → 强身份
 *        验签，一次调用给出「请求方是否持有一台已绑定设备」。
 *
 * 装配方（daemon 门 / 进程内引擎直连）只需给出已绑定设备登记集与
 * nonce 取用器，native 层不引入 HTTP 依赖。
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
    /// 验签后的设备指纹（daemon 授权表的键）
    std::string fingerprint;
    /// 设备自报 id（未绑定 id 与指纹的关系时仅供展示）
    std::string device_id;
    std::string user_falcon_id;
};

class DeviceClaimVerifier
{
public:
    DeviceClaimVerifier(std::shared_ptr<AttestedDeviceRegistry> registry,
                        NonceIssuer issue_nonce);

    /// @param claim_header `X-Falcon-Device` 头值（或 WS 握手同头）
    /// @return 验签通过返回调用者；旧自报值 / 格式错 / 未绑定 / 验签失败
    ///         一律 nullopt。线程安全。
    std::optional<VerifiedCaller> verify_header(
        const std::string& claim_header);

private:
    std::shared_ptr<AttestedDeviceRegistry> registry_;
    DeviceAttestationVerifier verifier_;
};

} // namespace falcon::accountd
