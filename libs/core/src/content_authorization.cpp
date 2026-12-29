/**
 * @file content_authorization.cpp
 * @brief SDK-017 separate discover/read/share authorization and chunk fetch gate
 */

#include <falcon/content_authorization.hpp>

#include <utility>

namespace falcon {

const char* content_access_action_name(ContentAccessAction action) noexcept {
    switch (action) {
        case ContentAccessAction::Discover: return "discover";
        case ContentAccessAction::Read: return "read";
        case ContentAccessAction::Share: return "share";
    }
    return "unknown";
}

const char* content_access_audience(ContentAccessAction action) noexcept {
    switch (action) {
        case ContentAccessAction::Discover: return "content:discover";
        case ContentAccessAction::Read: return "content:read";
        case ContentAccessAction::Share: return "content:share";
    }
    return "content:unknown";
}

const char* content_access_scope_name(ContentAccessAction action) noexcept {
    return content_access_action_name(action);
}

ContentAuthorizationService::ContentAuthorizationService(
    std::string audience_prefix)
    : audience_prefix_(std::move(audience_prefix)) {}

ContentAuthorizationService::GrantKey
ContentAuthorizationService::grant_key(const TenantScope& scope,
                                       const std::string& content_id,
                                       ContentAccessAction action) {
    return std::make_pair(encode_tenant_scope(scope),
                          std::make_pair(content_id, action));
}

bool ContentAuthorizationService::add_issuer(const GrantIssuerKey& key,
                                             std::string& error) {
    return grant_verifier_.add_issuer(key, error);
}

bool ContentAuthorizationService::register_device(const DeviceRecord& record,
                                                  const std::string& actor,
                                                  std::string& error) {
    return device_auth_.register_device(record, actor, error);
}

bool ContentAuthorizationService::revoke_device(const std::string& device_id,
                                                const std::string& actor,
                                                const std::string& reason,
                                                std::uint64_t now_epoch,
                                                std::string& error) {
    return device_auth_.revoke_device(device_id, actor, reason, now_epoch, error);
}

bool ContentAuthorizationService::publish_resource(
    const TenantScope& scope, const IndexedResource& resource,
    std::string& error) {
    return index_.publish_resource(scope, resource, error);
}

bool ContentAuthorizationService::grant_action(const ContentGrant& grant,
                                               std::string& error) {
    if (!valid_tenant_scope(grant.scope) || grant.content_id.empty() ||
        grant.digest_hex.empty() || grant.granted_by.empty() ||
        grant.expires_at_epoch <= grant.granted_at_epoch || grant.revision == 0) {
        error = "invalid_content_grant";
        return false;
    }
    const auto key = grant_key(grant.scope, grant.content_id, grant.action);
    const auto revoked = revocations_.find(key);
    if (revoked != revocations_.end()) {
        error = "action_revoked";
        return false;
    }
    if (grants_.count(key)) {
        error = "duplicate_content_grant";
        return false;
    }
    grants_.emplace(key, grant);
    error.clear();
    return true;
}

bool ContentAuthorizationService::revoke_action(
    const TenantScope& scope, const std::string& content_id,
    ContentAccessAction action, const std::string& actor,
    const std::string& reason, std::uint64_t now_epoch, std::string& error) {
    if (!valid_tenant_scope(scope)) {
        error = "invalid_tenant_scope";
        return false;
    }
    if (actor.empty()) {
        error = "missing_actor";
        return false;
    }
    const auto key = grant_key(scope, content_id, action);
    const auto existing = grants_.find(key);
    if (existing == grants_.end()) {
        error = "unknown_grant";
        return false;
    }
    revocations_[key] = std::make_pair(reason, now_epoch);
    grants_.erase(existing);
    error.clear();
    return true;
}

ContentAccessDecision ContentAuthorizationService::authorize(
    const SignedGrantDocument& document, const ChunkFetchRequest& request) {
    ContentAccessDecision decision;
    decision.action = request.action;
    decision.content_id = request.content_id;
    if (!valid_tenant_scope(request.scope)) {
        decision.reason_code = "invalid_tenant_scope";
        return decision;
    }
    decision.scope_key = encode_tenant_scope(request.scope);
    if (request.device_id.empty() || request.content_id.empty()) {
        decision.reason_code = "invalid_request";
        return decision;
    }

    SignedGrantClaim claim;
    std::string error;
    const std::string expected_audience =
        audience_prefix_ + content_access_action_name(request.action);
    if (!grant_verifier_.verify(document, expected_audience, request.now_epoch,
                                claim, error)) {
        decision.reason_code = error.empty() ? "malformed_grant" : error;
        return decision;
    }
    if (claim.scope != content_access_scope_name(request.action)) {
        decision.reason_code = "action_scope_mismatch";
        return decision;
    }
    if (claim.subject != request.device_id) {
        decision.reason_code = "device_mismatch";
        return decision;
    }
    if (claim.organization_id != request.scope.tenant_id) {
        decision.reason_code = "tenant_mismatch";
        return decision;
    }

    DeviceRecord device;
    if (!device_auth_.get(request.device_id, device)) {
        decision.reason_code = "unknown_device";
        return decision;
    }
    if (device.status == DeviceStatus::Revoked ||
        (device.revoked_at_epoch != 0 &&
         request.now_epoch >= device.revoked_at_epoch)) {
        decision.reason_code = "device_revoked";
        return decision;
    }

    const auto key = grant_key(request.scope, request.content_id, request.action);
    const auto granted = grants_.find(key);
    if (granted == grants_.end()) {
        decision.reason_code = "action_not_granted";
        return decision;
    }
    const auto& grant = granted->second;
    if (request.now_epoch < grant.granted_at_epoch) {
        decision.reason_code = "action_grant_not_yet_valid";
        return decision;
    }
    if (request.now_epoch >= grant.expires_at_epoch) {
        decision.reason_code = "action_grant_expired";
        return decision;
    }
    if (grant.digest_hex != request.digest_hex) {
        decision.reason_code = "digest_mismatch";
        return decision;
    }

    bool resource_found = false;
    for (const auto& resource :
         index_.query_resources(request.scope, request.digest_hex)) {
        if (resource.content_id == request.content_id) {
            resource_found = true;
            if (request.action != ContentAccessAction::Discover &&
                resource.size_bytes != request.total_size) {
                decision.reason_code = "resource_size_mismatch";
                return decision;
            }
            break;
        }
    }
    if (!resource_found) {
        decision.reason_code = "resource_not_found_in_scope";
        return decision;
    }

    if (request.action == ContentAccessAction::Discover) {
        if (request.offset != 0 || request.length != 0) {
            decision.reason_code = "invalid_discovery_request";
            return decision;
        }
    } else {
        if (request.length == 0 || request.total_size == 0 ||
            request.offset >= request.total_size ||
            request.length > request.total_size - request.offset) {
            decision.reason_code = "invalid_chunk_range";
            return decision;
        }
    }

    decision.allowed = true;
    decision.reason_code = "ok";
    decision.grant_revision = grant.revision;
    return decision;
}

} // namespace falcon
