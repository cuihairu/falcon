/**
 * @file content_authorization.hpp
 * @brief SDK-017 separate discover/read/share authorization and chunk fetch gate
 *
 * Composes SDK-013..016 primitives into the data-service gate: a signed grant
 * (SDK-014) is bound to a registered device (SDK-016) and an exact
 * (tenant, app, swarm) resource index entry (SDK-015), while an independent
 * per-(scope, content, action) ledger enforces separate discover/read/share
 * grants and revocation. Chunk offsets must stay inside the indexed size.
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <falcon/device_authorization.hpp>
#include <falcon/tenant_scoped_index.hpp>

namespace falcon {

enum class ContentAccessAction : std::uint8_t {
    Discover,
    Read,
    Share,
};

struct ContentGrant {
    TenantScope scope;
    std::string content_id;
    std::string digest_hex;
    ContentAccessAction action = ContentAccessAction::Read;
    std::uint64_t granted_at_epoch = 0;
    std::uint64_t expires_at_epoch = 0;
    std::string granted_by;
    std::uint64_t revision = 0;
};

struct ChunkFetchRequest {
    TenantScope scope;
    std::string device_id;
    std::string content_id;
    std::string digest_hex;
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    std::uint64_t total_size = 0;
    ContentAccessAction action = ContentAccessAction::Read;
    std::uint64_t now_epoch = 0;
};

struct ContentAccessDecision {
    bool allowed = false;
    std::string reason_code;
    std::string scope_key;
    std::string content_id;
    ContentAccessAction action = ContentAccessAction::Read;
    std::uint64_t grant_revision = 0;
};

[[nodiscard]] const char* content_access_action_name(
    ContentAccessAction action) noexcept;
[[nodiscard]] const char* content_access_audience(
    ContentAccessAction action) noexcept;
[[nodiscard]] const char* content_access_scope_name(
    ContentAccessAction action) noexcept;

class ContentAuthorizationService {
public:
    explicit ContentAuthorizationService(std::string audience_prefix = "content:");

    bool add_issuer(const GrantIssuerKey& key, std::string& error);
    bool register_device(const DeviceRecord& record, const std::string& actor,
                         std::string& error);
    bool revoke_device(const std::string& device_id, const std::string& actor,
                       const std::string& reason, std::uint64_t now_epoch,
                       std::string& error);
    bool publish_resource(const TenantScope& scope,
                          const IndexedResource& resource, std::string& error);
    bool grant_action(const ContentGrant& grant, std::string& error);
    bool revoke_action(const TenantScope& scope, const std::string& content_id,
                       ContentAccessAction action, const std::string& actor,
                       const std::string& reason, std::uint64_t now_epoch,
                       std::string& error);

    /// Full data-service gate for a chunk fetch / discovery / share request.
    ContentAccessDecision authorize(const SignedGrantDocument& document,
                                    const ChunkFetchRequest& request);

    [[nodiscard]] std::size_t active_grant_count() const noexcept {
        return grants_.size();
    }

private:
    using GrantKey = std::pair<std::string, std::pair<std::string, ContentAccessAction>>;
    static GrantKey grant_key(const TenantScope& scope,
                              const std::string& content_id,
                              ContentAccessAction action);

    std::string audience_prefix_;
    SignedGrantVerifier grant_verifier_;
    DeviceAuthorization device_auth_;
    TenantScopedIndex index_;
    std::map<GrantKey, ContentGrant> grants_;
    std::map<GrantKey, std::pair<std::string, std::uint64_t>> revocations_;
};

} // namespace falcon
