/**
 * @file device_claim_verifier.cpp
 * @brief 设备声明验签链实现（todo ACC-SRV-006）
 *
 * @author Falcon Team
 * @date 2025-12-27
 */

#include "falcon/accountd/device_claim_verifier.hpp"

namespace falcon::accountd {

DeviceClaimVerifier::DeviceClaimVerifier(
    std::shared_ptr<AttestedDeviceRegistry> registry)
    : DeviceClaimVerifier(std::move(registry), DeviceLookup{})
{
}

DeviceClaimVerifier::DeviceClaimVerifier(
    std::shared_ptr<AttestedDeviceRegistry> registry, DeviceLookup lookup,
    DaemonFingerprintMap to_daemon_id)
    : registry_(std::move(registry)),
      lookup_(std::move(lookup)),
      verifier_(registry_, 4096, std::move(to_daemon_id))
{
}

std::unique_ptr<DeviceClaimVerifier> DeviceClaimVerifier::from_core(
    const std::string& account_base_url, const std::string& service_token,
    long timeout_ms)
{
    // 公钥即身份：本地验签把声明的公钥与其指纹、签名三者互绑，登记集
    // 只需「公钥 32 字节即可」；「是否 bound 且归属」由账号服务 lookup
    // 权威判定（非 bound 结论按指纹负缓存）
    return std::unique_ptr<DeviceClaimVerifier>(new DeviceClaimVerifier(
        std::make_shared<AttestedDeviceRegistry>(
            [](const std::string&) -> std::optional<AttestedDevice> {
                return AttestedDevice{};
            }),
        make_http_device_lookup(account_base_url, service_token, timeout_ms),
        account_fingerprint_to_daemon_id()));
}

std::optional<VerifiedCaller> DeviceClaimVerifier::verify_header(
    const std::string& claim_header)
{
    const auto claim = decode_device_claim(claim_header);
    if (!claim) {
        return std::nullopt;
    }
    const auto device = verifier_.verify_with_account(*claim, lookup_);
    if (!device) {
        return std::nullopt;
    }
    return VerifiedCaller{claim->fingerprint, device->device_id,
                          device->user_falcon_id};
}

} // namespace falcon::accountd
