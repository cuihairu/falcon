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
    std::shared_ptr<AttestedDeviceRegistry> registry, NonceIssuer issue_nonce)
    : registry_(std::move(registry)),
      verifier_(registry_, std::move(issue_nonce))
{
}

std::optional<VerifiedCaller> DeviceClaimVerifier::verify_header(
    const std::string& claim_header)
{
    const auto claim = decode_device_claim(claim_header);
    if (!claim) {
        return std::nullopt;
    }
    const auto device = verifier_.verify(*claim);
    if (!device) {
        return std::nullopt;
    }
    return VerifiedCaller{claim->fingerprint, claim->device_id,
                          device->user_falcon_id};
}

} // namespace falcon::accountd
