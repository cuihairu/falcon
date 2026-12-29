/**
 * @file revocation_degradation.hpp
 * @brief SDK-018 revocation, managed-network degradation and standalone fallback
 *
 * Enforces fail-closed managed fetches when authorization is revoked or the
 * managed channel is interrupted: no unauthorized origin fallback is ever
 * permitted. Independent downloads from explicitly self-owned hosts continue
 * to work without consulting managed grants or revocation state.
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <falcon/content_authorization.hpp>

namespace falcon {

enum class FetchChannel : std::uint8_t {
    Managed,
    Standalone,
    Denied,
};

struct FetchDecision {
    bool allowed = false;
    FetchChannel channel = FetchChannel::Denied;
    bool allow_origin_fallback = false;
    bool standalone_preserved = true;
    std::string reason_code;
};

struct FetchIntent {
    bool managed = true;
    bool self_owned_source = false;
    std::string origin_host;
    std::uint64_t now_epoch = 0;
    ChunkFetchRequest chunk;
    SignedGrantDocument grant;
};

enum class RevocationKind : std::uint8_t {
    Action,
    Device,
    Tenant,
};

struct RevocationEntry {
    RevocationKind kind = RevocationKind::Action;
    std::string scope_key;
    std::string content_id;
    ContentAccessAction action = ContentAccessAction::Read;
    std::string device_id;
    std::string tenant_id;
    std::uint64_t epoch = 0;
    std::string reason;
};

class RevocationDegradationController {
public:
    explicit RevocationDegradationController(
        ContentAuthorizationService& authorization);

    void set_managed_origin_hosts(std::vector<std::string> hosts);
    void set_standalone_allowed_hosts(std::vector<std::string> hosts);

    bool revoke_action(const TenantScope& scope, const std::string& content_id,
                       ContentAccessAction action, const std::string& actor,
                       const std::string& reason, std::uint64_t now_epoch,
                       std::string& error);
    bool revoke_device(const std::string& device_id, const std::string& actor,
                       const std::string& reason, std::uint64_t now_epoch,
                       std::string& error);
    bool revoke_tenant(const std::string& tenant_id, const std::string& actor,
                       const std::string& reason, std::uint64_t now_epoch,
                       std::string& error);

    void on_interruption(std::uint64_t now_epoch);
    void on_restoration(std::uint64_t now_epoch);
    [[nodiscard]] bool managed_available() const noexcept {
        return managed_available_;
    }
    [[nodiscard]] std::uint64_t last_interruption_epoch() const noexcept {
        return last_interruption_epoch_;
    }
    [[nodiscard]] std::size_t revocation_count() const noexcept {
        return revocations_.size();
    }

    /// Evaluate one fetch intent; managed failures never authorize origin
    /// fallback, while self-owned standalone downloads remain available.
    FetchDecision submit(const FetchIntent& intent) const;

private:
    bool revoked_for(const FetchIntent& intent,
                     std::uint64_t now_epoch) const;
    static bool host_allowed(const std::vector<std::string>& hosts,
                             const std::string& host);

    ContentAuthorizationService& authorization_;
    std::vector<std::string> managed_origin_hosts_;
    std::vector<std::string> standalone_allowed_hosts_;
    std::vector<RevocationEntry> revocations_;
    bool managed_available_ = true;
    std::uint64_t last_interruption_epoch_ = 0;
};

const char* fetch_channel_name(FetchChannel channel) noexcept;

} // namespace falcon
