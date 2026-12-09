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
#include <chrono>
#include <unordered_map>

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

/// 负缓存窗（解绑 → daemon 门失权的上限时延）
constexpr std::int64_t kVerdictTtlS = 30;
constexpr std::size_t kMaxCachedVerdicts = 4096;

std::int64_t now_s()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

bool is_lower_hex(const std::string& text)
{
    return !text.empty() &&
           std::all_of(text.begin(), text.end(), [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

} // namespace

DaemonFingerprintMap account_fingerprint_to_daemon_id()
{
    return [](const std::string& fingerprint) -> std::string {
        // 声明指纹 = sha256(公钥) 前 32 hex → 授权表键补零到 64 hex，
        // 与 daemon 本地设备身份完整摘要同源
        if (fingerprint.size() != 32 || !is_lower_hex(fingerprint)) {
            return {};
        }
        return fingerprint + std::string(32, '0');
    };
}

DeviceAttestationVerifier::DeviceAttestationVerifier(
    std::shared_ptr<AttestedDeviceRegistry> registry,
    std::size_t max_seen_nonces,
    DaemonFingerprintMap to_daemon_id)
    : registry_(std::move(registry)),
      max_seen_nonces_(max_seen_nonces == 0 ? 1 : max_seen_nonces),
      to_daemon_id_(std::move(to_daemon_id))
{
}

std::optional<AttestedDevice> DeviceAttestationVerifier::verify(
    const DeviceClaim& claim)
{
    if (!registry_ || claim.nonce.empty()) {
        return std::nullopt;
    }
    // 1. 公钥 → 指纹必须自洽，且登记集判为已绑定（解绑即失权）
    const auto public_key = decode_device_public_key(claim.public_key_b64url);
    if (!public_key || device_fingerprint_hex(*public_key) != claim.fingerprint) {
        return std::nullopt;
    }
    //    登记集条目的 public_key 为空 = 「公钥自洽即身份」（生产形态）；
    //    非空则须与声明公钥一致（测试/离线登记集）
    const auto device = registry_->lookup(claim.fingerprint);
    if (!device ||
        (!device->public_key.empty() && device->public_key != *public_key)) {
        return std::nullopt;
    }

    // 2. 签名域在本地用设备公钥验证
    const auto signature = decode_b64url(claim.signature_b64url);
    if (!signature ||
        !verify_attest_signature(*public_key, *signature,
                                 attest_signing_message(claim.nonce))) {
        return std::nullopt;
    }

    // 3. 同一 nonce 只认一次（重放拒绝）；登记与判定同锁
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
    AttestedDevice bound = *device;
    bound.device_id = to_daemon_id_ ? to_daemon_id_(claim.fingerprint)
                                    : claim.fingerprint;
    if (bound.device_id.empty()) {
        return std::nullopt;
    }
    return bound;
}

std::optional<AttestedDevice> DeviceAttestationVerifier::verify_with_account(
    const DeviceClaim& claim, const DeviceLookup& lookup)
{
    if (!lookup) {
        return verify(claim);
    }
    // 负缓存：窗内已知非 bound 的指纹直接拒（不触网）
    if (const auto cached = cached_verdict(claim.fingerprint);
        cached && *cached != DeviceLookupVerdict::kBound) {
        return std::nullopt;
    }
    auto device = verify(claim);
    if (!device) {
        return std::nullopt;
    }
    const DeviceLookupVerdict verdict = lookup(claim.fingerprint);
    remember_verdict(claim.fingerprint, verdict);
    // 账号服务说不是 bound 即失权
    if (verdict != DeviceLookupVerdict::kBound) {
        return std::nullopt;
    }
    return device;
}

void DeviceAttestationVerifier::remember_verdict(
    const std::string& fingerprint, DeviceLookupVerdict verdict)
{
    // kInconclusive 不作结论（下次重试）；其余结论记入缓存
    if (verdict == DeviceLookupVerdict::kInconclusive) {
        return;
    }
    std::lock_guard<std::mutex> lock(verdict_mutex_);
    verdicts_[fingerprint] = {verdict, now_s()};
    if (verdicts_.size() > kMaxCachedVerdicts) {
        verdicts_.erase(verdicts_.begin());
    }
}

std::optional<DeviceLookupVerdict> DeviceAttestationVerifier::cached_verdict(
    const std::string& fingerprint)
{
    std::lock_guard<std::mutex> lock(verdict_mutex_);
    const auto it = verdicts_.find(fingerprint);
    if (it == verdicts_.end()) {
        return std::nullopt;
    }
    if (now_s() - it->second.second > kVerdictTtlS) {
        verdicts_.erase(it);
        return std::nullopt;
    }
    return it->second.first;
}

} // namespace falcon::accountd
