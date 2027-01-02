/**
 * @file device_authorization.cpp
 * @brief SDK-016 device registration and short-lived access authorization
 */

#include <falcon/device_authorization.hpp>

#include <algorithm>
#include <utility>

namespace falcon {

namespace {

bool valid_hex_digest(const std::string& value) {
    return !value.empty() && value.size() <= 128 && value.size() % 2 == 0 &&
           value.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
}

} // namespace

const char* device_access_event_kind_name(DeviceAccessEventKind kind) noexcept {
    switch (kind) {
        case DeviceAccessEventKind::Registered: return "registered";
        case DeviceAccessEventKind::Authorized: return "authorized";
        case DeviceAccessEventKind::Renewed: return "renewed";
        case DeviceAccessEventKind::Revoked: return "revoked";
    }
    return "unknown";
}

DeviceAuthorization::DeviceAuthorization(std::string audience)
    : audience_(std::move(audience)) {}

void DeviceAuthorization::append_event(DeviceAccessEventKind kind,
                                       const std::string& device_id,
                                       const std::string& actor,
                                       const std::string& reason,
                                       std::uint64_t now_epoch) {
    DeviceAccessEvent event;
    event.sequence = events_.size() + 1;
    event.device_id = device_id;
    event.kind = kind;
    event.actor = actor;
    event.reason = reason;
    event.timestamp_epoch = now_epoch;
    events_.push_back(std::move(event));
}

bool DeviceAuthorization::add_issuer(const GrantIssuerKey& key,
                                     std::string& error) {
    return verifier_.add_issuer(key, error);
}

bool DeviceAuthorization::register_device(const DeviceRecord& record,
                                          const std::string& actor,
                                          std::string& error) {
    if (record.device_id.empty() || record.tenant_id.empty() ||
        record.app_id.empty() || !valid_hex_digest(record.credential_fingerprint) ||
        record.allowed_scopes.empty()) {
        error = "invalid_device_record";
        return false;
    }
    for (const auto& scope : record.allowed_scopes) {
        if (scope.empty()) {
            error = "invalid_device_scope";
            return false;
        }
    }
    if (actor.empty()) {
        error = "missing_actor";
        return false;
    }
    if (devices_.count(record.device_id)) {
        error = "duplicate_device_id";
        return false;
    }
    devices_.emplace(record.device_id, record);
    append_event(DeviceAccessEventKind::Registered, record.device_id, actor,
                 "", record.registered_at_epoch);
    error.clear();
    return true;
}

bool DeviceAuthorization::revoke_device(const std::string& device_id,
                                        const std::string& actor,
                                        const std::string& reason,
                                        std::uint64_t now_epoch,
                                        std::string& error) {
    const auto it = devices_.find(device_id);
    if (it == devices_.end()) {
        error = "unknown_device";
        return false;
    }
    if (actor.empty()) {
        error = "missing_actor";
        return false;
    }
    if (it->second.status == DeviceStatus::Revoked) {
        error = "already_revoked";
        return false;
    }
    it->second.status = DeviceStatus::Revoked;
    it->second.revoked_at_epoch = now_epoch;
    it->second.revoke_reason = reason;
    authorizations_.erase(device_id);
    append_event(DeviceAccessEventKind::Revoked, device_id, actor, reason,
                 now_epoch);
    error.clear();
    return true;
}

bool DeviceAuthorization::authorize(const SignedGrantDocument& document,
                                    std::uint64_t now_epoch,
                                    DeviceAccessGrant& out,
                                    std::string& error) {
    SignedGrantClaim claim;
    if (!verifier_.verify(document, audience_, now_epoch, claim, error)) {
        return false;
    }
    const auto it = devices_.find(claim.subject);
    if (it == devices_.end()) {
        error = "unknown_device";
        return false;
    }
    const auto& device = it->second;
    if (device.status == DeviceStatus::Revoked ||
        (device.revoked_at_epoch != 0 && now_epoch >= device.revoked_at_epoch)) {
        error = "device_revoked";
        return false;
    }
    if (claim.organization_id != device.tenant_id) {
        error = "tenant_mismatch";
        return false;
    }
    if (claim.issued_at_epoch < device.registered_at_epoch) {
        error = "grant_before_registration";
        return false;
    }
    if (std::find(device.allowed_scopes.begin(), device.allowed_scopes.end(),
                  claim.scope) == device.allowed_scopes.end()) {
        error = "scope_not_allowed";
        return false;
    }
    if (claim.expires_at_epoch - claim.issued_at_epoch >
        kMaxDeviceAccessTtlSeconds) {
        error = "grant_ttl_too_long";
        return false;
    }
    const bool is_renewal = authorizations_.count(device.device_id) > 0;
    if (is_renewal) {
        const auto& previous = authorizations_.at(device.device_id);
        if (claim.issued_at_epoch < previous.issued_at_epoch ||
            (claim.issued_at_epoch == previous.issued_at_epoch &&
             claim.nonce == previous.nonce)) {
            error = "stale_renewal";
            return false;
        }
    }
    if (is_renewal) {
        authorizations_.erase(device.device_id);
    }
    DeviceAccessGrant grant;
    grant.device_id = device.device_id;
    grant.tenant_id = device.tenant_id;
    grant.app_id = device.app_id;
    grant.scope = claim.scope;
    grant.nonce = claim.nonce;
    grant.issued_at_epoch = claim.issued_at_epoch;
    grant.expires_at_epoch = claim.expires_at_epoch;
    authorizations_.emplace(device.device_id, grant);
    append_event(is_renewal ? DeviceAccessEventKind::Renewed
                            : DeviceAccessEventKind::Authorized,
                 device.device_id, claim.issuer,
                 is_renewal ? "renewed" : "issued", now_epoch);
    out = std::move(grant);
    error.clear();
    return true;
}

bool DeviceAuthorization::get(const std::string& device_id,
                              DeviceRecord& out) const {
    const auto it = devices_.find(device_id);
    if (it == devices_.end()) return false;
    out = it->second;
    return true;
}

std::vector<DeviceAccessEvent> DeviceAuthorization::events(
    const std::string& device_id) const {
    std::vector<DeviceAccessEvent> result;
    for (const auto& event : events_) {
        if (device_id.empty() || event.device_id == device_id) {
            result.push_back(event);
        }
    }
    return result;
}  // GCOVR_EXCL_LINE

} // namespace falcon
