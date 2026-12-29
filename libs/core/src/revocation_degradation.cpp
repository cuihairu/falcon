/**
 * @file revocation_degradation.cpp
 * @brief SDK-018 revocation, degradation and standalone download preservation
 */

#include <falcon/revocation_degradation.hpp>

#include <algorithm>
#include <cctype>
#include <utility>

namespace falcon {

namespace {

std::string lowercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    return value;
}

} // namespace

const char* fetch_channel_name(FetchChannel channel) noexcept {
    switch (channel) {
        case FetchChannel::Managed: return "managed";
        case FetchChannel::Standalone: return "standalone";
        case FetchChannel::Denied: return "denied";
    }
    return "unknown";
}

RevocationDegradationController::RevocationDegradationController(
    ContentAuthorizationService& authorization)
    : authorization_(authorization) {}

void RevocationDegradationController::set_managed_origin_hosts(
    std::vector<std::string> hosts) {
    managed_origin_hosts_ = std::move(hosts);
}

void RevocationDegradationController::set_standalone_allowed_hosts(
    std::vector<std::string> hosts) {
    standalone_allowed_hosts_ = std::move(hosts);
}

bool RevocationDegradationController::host_allowed(
    const std::vector<std::string>& hosts, const std::string& host) {
    if (host.empty()) return false;
    const std::string needle = lowercase(host);
    return std::any_of(hosts.begin(), hosts.end(),
                       [&](const std::string& candidate) {
                           return lowercase(candidate) == needle;
                       });
}

bool RevocationDegradationController::revoke_action(
    const TenantScope& scope, const std::string& content_id,
    ContentAccessAction action, const std::string& actor,
    const std::string& reason, std::uint64_t now_epoch, std::string& error) {
    if (!authorization_.revoke_action(scope, content_id, action, actor, reason,
                                      now_epoch, error)) {
        return false;
    }
    RevocationEntry entry;
    entry.kind = RevocationKind::Action;
    entry.scope_key = encode_tenant_scope(scope);
    entry.content_id = content_id;
    entry.action = action;
    entry.epoch = now_epoch;
    entry.reason = reason;
    revocations_.push_back(std::move(entry));
    return true;
}

bool RevocationDegradationController::revoke_device(
    const std::string& device_id, const std::string& actor,
    const std::string& reason, std::uint64_t now_epoch, std::string& error) {
    if (!authorization_.revoke_device(device_id, actor, reason, now_epoch,
                                      error)) {
        return false;
    }
    RevocationEntry entry;
    entry.kind = RevocationKind::Device;
    entry.device_id = device_id;
    entry.epoch = now_epoch;
    entry.reason = reason;
    revocations_.push_back(std::move(entry));
    return true;
}

bool RevocationDegradationController::revoke_tenant(
    const std::string& tenant_id, const std::string& actor,
    const std::string& reason, std::uint64_t now_epoch, std::string& error) {
    if (tenant_id.empty() || actor.empty()) {
        error = "invalid_revocation";
        return false;
    }
    RevocationEntry entry;
    entry.kind = RevocationKind::Tenant;
    entry.tenant_id = tenant_id;
    entry.epoch = now_epoch;
    entry.reason = reason;
    revocations_.push_back(std::move(entry));
    error.clear();
    return true;
}

void RevocationDegradationController::on_interruption(
    std::uint64_t now_epoch) {
    managed_available_ = false;
    last_interruption_epoch_ = now_epoch;
}

void RevocationDegradationController::on_restoration(
    std::uint64_t now_epoch) {
    (void)now_epoch;
    managed_available_ = true;
}

bool RevocationDegradationController::revoked_for(
    const FetchIntent& intent, std::uint64_t now_epoch) const {
    const std::string scope_key =
        valid_tenant_scope(intent.chunk.scope)
            ? encode_tenant_scope(intent.chunk.scope)
            : std::string{};
    for (const auto& entry : revocations_) {
        if (entry.epoch > now_epoch) continue;
        switch (entry.kind) {
            case RevocationKind::Action:
                if (!scope_key.empty() && entry.scope_key == scope_key &&
                    entry.content_id == intent.chunk.content_id &&
                    entry.action == intent.chunk.action) {
                    return true;
                }
                break;
            case RevocationKind::Device:
                if (entry.device_id == intent.chunk.device_id) return true;
                break;
            case RevocationKind::Tenant:
                if (entry.tenant_id == intent.chunk.scope.tenant_id) return true;
                break;
        }
    }
    return false;
}

FetchDecision RevocationDegradationController::submit(
    const FetchIntent& intent) const {
    FetchDecision decision;
    decision.standalone_preserved = true;
    if (!intent.managed) {
        if (!intent.self_owned_source) {
            decision.reason_code = "standalone_requires_self_owned_source";
            return decision;
        }
        if (!host_allowed(standalone_allowed_hosts_, intent.origin_host)) {
            decision.reason_code = "standalone_host_not_allowed";
            return decision;
        }
        decision.allowed = true;
        decision.channel = FetchChannel::Standalone;
        decision.allow_origin_fallback = true;
        decision.reason_code = "ok";
        return decision;
    }

    if (!managed_available_) {
        decision.reason_code = "managed_network_unavailable";
        return decision;
    }
    if (revoked_for(intent, intent.now_epoch)) {
        decision.reason_code = "authorization_revoked";
        return decision;
    }
    ChunkFetchRequest request = intent.chunk;
    request.now_epoch = intent.now_epoch;
    const auto auth = authorization_.authorize(intent.grant, request);
    if (!auth.allowed) {
        decision.reason_code = auth.reason_code;
        return decision;
    }
    if (!host_allowed(managed_origin_hosts_, intent.origin_host)) {
        decision.reason_code = "origin_host_not_authorized";
        return decision;
    }
    decision.allowed = true;
    decision.channel = FetchChannel::Managed;
    decision.allow_origin_fallback = true;
    decision.reason_code = "ok";
    return decision;
}

} // namespace falcon
