/**
 * @file device_group_recovery.cpp
 * @brief 无可信设备时的设备组恢复实现——正文见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "falcon/protocols/net/device_group_recovery.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <random>

namespace falcon::net {
namespace {

std::string norm_key(const std::string& id)
{
    std::string out;
    out.reserve(id.size());
    for (char c : id) {
        out.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

/// 随机 hex 串（与组邀请码同姿态：短生命周期不值得常驻引擎）
std::string random_hex(std::size_t nbytes)
{
    std::random_device rd;
    std::uniform_int_distribution<int> dist(0, 15);
    std::string out;
    out.reserve(nbytes * 2);
    for (std::size_t i = 0; i < nbytes * 2; ++i) {
        out.push_back("0123456789abcdef"[static_cast<std::size_t>(dist(rd))]);
    }
    return out;
}

std::function<std::int64_t()> default_clock()
{
    return [] {
        return std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count();
    };
}

/// 身份占有性证明：私钥须推出所声称 device_id（归一小写 hex）。
/// 失败返回空串——任何烧码/建组副作用都不允许发生在证明之前。
std::string verify_possession(
    const std::array<uint8_t, kDeviceSecretBytes>& device_secret,
    const std::string& device_id)
{
    DeviceIdentity identity;
    if (!ed25519_keypair_from_seed(device_secret, identity)) {
        return {};
    }
    static const char* kDigits = "0123456789abcdef";
    std::string derived_hex;
    derived_hex.reserve(identity.public_key.size() * 2);
    for (uint8_t b : identity.public_key) {
        derived_hex.push_back(kDigits[b >> 4]);
        derived_hex.push_back(kDigits[b & 0x0f]);
    }
    if (derived_hex != norm_key(device_id)) {
        return {};
    }
    return derived_hex;
}

} // namespace

GroupRecoveryService::GroupRecoveryService(
    DeviceGroupStore& groups, std::function<std::int64_t()> now)
    : groups_(groups), now_(now ? std::move(now) : default_clock())
{
}

RecoveryStartError GroupRecoveryService::configure_selfhosted(
    const std::string& passphrase, int max_attempts)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (passphrase.empty()) {
        // 空口令 = 关闭自托管恢复路径（安全默认；已配置的被一并撤销）
        selfhosted_configured_ = false;
        selfhosted_passphrase_.clear();
        selfhosted_attempts_left_ = 0;
        return RecoveryStartError::kNone;
    }
    if (max_attempts <= 0) {
        return RecoveryStartError::kBadInput;
    }
    selfhosted_configured_ = true;
    selfhosted_passphrase_ = passphrase;
    selfhosted_attempts_left_ = max_attempts;
    return RecoveryStartError::kNone;
}

RecoveryStartResult GroupRecoveryService::start_email_recovery(
    const std::string& email, const RecoveryCodeSender& sender,
    int ttl_seconds, int max_attempts)
{
    RecoveryStartResult result;
    const std::string key = norm_key(email);
    if (key.empty() || ttl_seconds <= 0 || max_attempts <= 0) {
        result.error = RecoveryStartError::kBadInput;
        return result;
    }

    Request request;
    request.code = random_hex(4);  // 8 位 hex：人工可输入量级
    request.expires_at = now_() + ttl_seconds;
    request.attempts_left = max_attempts;

    // 先投递后落账：投递失败不留「收不到码的在途请求」（同邮箱旧请求
    // 不被这次失败作废）
    if (!sender || !sender(key, request.code)) {
        result.error = RecoveryStartError::kSenderFailed;
        return result;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    by_email_[key] = request;  // 重发即作废旧码、重置额度
    result.expires_at = request.expires_at;
    return result;
}

RecoveryOutcome GroupRecoveryService::redeem_email_recovery(
    const std::string& email, const std::string& code,
    const std::string& group_name, const std::string& device_id,
    const std::array<uint8_t, kDeviceSecretBytes>& device_secret,
    const std::string& device_name)
{
    RecoveryOutcome outcome;
    const std::string key = norm_key(email);
    if (key.empty() || code.empty() || group_name.empty()
            || norm_key(device_id).empty()) {
        outcome.error = RecoveryRedeemError::kMalformed;
        return outcome;
    }
    // 占有性证明先于台账副作用（错误不烧码——join_with_invite 同款纪律）
    const std::string derived = verify_possession(device_secret, device_id);
    if (derived.empty()) {
        outcome.error = RecoveryRedeemError::kBadKey;
        return outcome;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = by_email_.find(key);
    if (it == by_email_.end()) {
        outcome.error = RecoveryRedeemError::kNoRequest;
        return outcome;
    }
    Request& request = it->second;
    if (now_() >= request.expires_at) {
        outcome.error = RecoveryRedeemError::kExpired;
        return outcome;
    }
    if (request.used) {
        outcome.error = RecoveryRedeemError::kUsed;
        return outcome;
    }
    if (request.attempts_left <= 0) {
        // 锁定面：额度扣尽的请求对正确的码同样不放行（防在线穷举）
        outcome.error = RecoveryRedeemError::kAttemptsExhausted;
        return outcome;
    }
    if (request.code != norm_key(code)) {
        // 错码扣次；扣尽锁定（正确的码也不再放行，须重发起）
        if (request.attempts_left > 0) {
            request.attempts_left -= 1;
        }
        outcome.error = request.attempts_left > 0
                            ? RecoveryRedeemError::kWrongCode
                            : RecoveryRedeemError::kAttemptsExhausted;
        return outcome;
    }

    // 重建新组：恢复者为唯一首成员（组内管理面即成员资格，DDC-009
    // 暂行治理）；权限表不在本服务触达范围——恢复零授权（验收「不
    // 自动开放已有 NAS 能力」）。
    request.used = true;  // 一次性：核销即烧码
    outcome.group = groups_.create_group(group_name, derived, device_name);
    return outcome;
}

RecoveryOutcome GroupRecoveryService::redeem_selfhosted_recovery(
    const std::string& passphrase, const std::string& group_name,
    const std::string& device_id,
    const std::array<uint8_t, kDeviceSecretBytes>& device_secret,
    const std::string& device_name)
{
    RecoveryOutcome outcome;
    if (passphrase.empty() || group_name.empty()
            || norm_key(device_id).empty()) {
        outcome.error = RecoveryRedeemError::kMalformed;
        return outcome;
    }
    const std::string derived = verify_possession(device_secret, device_id);
    if (derived.empty()) {
        outcome.error = RecoveryRedeemError::kBadKey;
        return outcome;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (!selfhosted_configured_) {
        outcome.error = RecoveryRedeemError::kDisabled;
        return outcome;
    }
    if (selfhosted_attempts_left_ <= 0) {
        // 锁定面：额度扣尽后正确口令同样不放行（部署侧重启/重配置解锁）
        outcome.error = RecoveryRedeemError::kAttemptsExhausted;
        return outcome;
    }
    if (passphrase != selfhosted_passphrase_) {
        // 错口令扣次；扣尽锁定（部署侧重启或重配置解锁）
        if (selfhosted_attempts_left_ > 0) {
            selfhosted_attempts_left_ -= 1;
        }
        outcome.error = selfhosted_attempts_left_ > 0
                            ? RecoveryRedeemError::kWrongPassphrase
                            : RecoveryRedeemError::kAttemptsExhausted;
        return outcome;
    }

    outcome.group = groups_.create_group(group_name, derived, device_name);
    return outcome;
}

} // namespace falcon::net
