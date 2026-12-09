/**
 * @file device_attestation_verifier.cpp
 * @brief daemon 设备声明验签器实现（todo ACC-SRV-006）
 *
 * @author Falcon Team
 * @date 2025-12-27
 */

#include "falcon/accountd/device_attestation_verifier.hpp"

#include "jwt.hpp"

#include <algorithm>

namespace falcon::accountd {

namespace {

std::optional<std::string> decode_b64url(const std::string& text)
{
    try {
        return base64url_decode(text);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

} // namespace

DeviceAttestationVerifier::DeviceAttestationVerifier(
    std::shared_ptr<AttestedDeviceRegistry> registry,
    NonceIssuer issue_nonce, std::size_t max_seen_nonces)
    : registry_(std::move(registry)),
      issue_nonce_(std::move(issue_nonce)),
      max_seen_nonces_(max_seen_nonces == 0 ? 1 : max_seen_nonces)
{
}

std::optional<AttestedDevice> DeviceAttestationVerifier::verify(
    const DeviceClaim& claim)
{
    if (!registry_ || !issue_nonce_ || claim.nonce.empty()) {
        return std::nullopt;
    }
    // 1. 公钥 → 指纹必须自洽，且登记集判为已绑定（解绑即失权）
    const auto public_key = decode_device_public_key(claim.public_key_b64url);
    if (!public_key || device_fingerprint_hex(*public_key) != claim.fingerprint) {
        return std::nullopt;
    }
    const auto device = registry_->lookup(claim.fingerprint);
    if (!device || device->public_key != *public_key) {
        return std::nullopt;
    }

    // 2. 取服务端 nonce：声明里的 nonce 只是「我用的是哪一个」，由服务端
    //    作为凭据；取不到或对不上即不可验
    const auto issued = issue_nonce_(claim.fingerprint);
    if (!issued || *issued != claim.nonce) {
        return std::nullopt;
    }

    // 3. 签名域在本地用设备公钥验证
    const auto signature = decode_b64url(claim.signature_b64url);
    if (!signature ||
        !verify_attest_signature(*public_key, *signature,
                                 attest_signing_message(claim.nonce))) {
        return std::nullopt;
    }

    // 4. 同一 nonce 只认一次（重放拒绝）；登记与判定同锁
    {
        std::lock_guard<std::mutex> lock(nonce_mutex_);
        if (std::find(seen_nonces_.begin(), seen_nonces_.end(), claim.nonce) !=
            seen_nonces_.end()) {
            return std::nullopt;
        }
        seen_nonces_.push_back(claim.nonce);
        while (seen_nonces_.size() > max_seen_nonces_) {
            seen_nonces_.pop_front();
        }
    }
    return device;
}

} // namespace falcon::accountd
