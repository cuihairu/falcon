/**
 * @file device_authorization.hpp
 * @brief SDK-016 device registration and short-lived access authorization
 *
 * Ties SDK-014 signed grants to a registered device identity with an explicit
 * allowed scope set, short validity cap, monotonic renewal and immediate
 * revocation. All registration/authorization/renewal/revocation transitions
 * produce ordered audit events.
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <falcon/signed_grant.hpp>

namespace falcon {

/// Maximum validity of a single device access grant (seconds).
inline constexpr std::uint64_t kMaxDeviceAccessTtlSeconds = 3600ULL;

enum class DeviceStatus : std::uint8_t {
    Active,
    Revoked,
};

enum class DeviceAccessEventKind : std::uint8_t {
    Registered,
    Authorized,
    Renewed,
    Revoked,
};

struct DeviceRecord {
    std::string device_id;
    std::string tenant_id;
    std::string app_id;
    std::string credential_fingerprint;  // hex digest of device credential
    std::vector<std::string> allowed_scopes;
    std::uint64_t registered_at_epoch = 0;
    DeviceStatus status = DeviceStatus::Active;
    std::uint64_t revoked_at_epoch = 0;
    std::string revoke_reason;
};

struct DeviceAccessEvent {
    std::uint64_t sequence = 0;
    std::string device_id;
    DeviceAccessEventKind kind = DeviceAccessEventKind::Registered;
    std::string actor;
    std::string reason;
    std::uint64_t timestamp_epoch = 0;
};

struct DeviceAccessGrant {
    std::string device_id;
    std::string tenant_id;
    std::string app_id;
    std::string scope;
    std::string nonce;
    std::uint64_t issued_at_epoch = 0;
    std::uint64_t expires_at_epoch = 0;
};

class DeviceAuthorization {
public:
    explicit DeviceAuthorization(std::string audience = "device-access");

    bool add_issuer(const GrantIssuerKey& key, std::string& error);
    bool register_device(const DeviceRecord& record, const std::string& actor,
                         std::string& error);
    bool revoke_device(const std::string& device_id, const std::string& actor,
                       const std::string& reason, std::uint64_t now_epoch,
                       std::string& error);

    /// Verify the signed access grant against registration, scope, TTL and
    /// revocation state; a successful call records the active authorization.
    bool authorize(const SignedGrantDocument& document,
                   std::uint64_t now_epoch,
                   DeviceAccessGrant& out,
                   std::string& error);

    [[nodiscard]] bool get(const std::string& device_id,
                           DeviceRecord& out) const;
    [[nodiscard]] std::vector<DeviceAccessEvent> events(
        const std::string& device_id = {}) const;
    [[nodiscard]] std::size_t authorization_count() const noexcept {
        return authorizations_.size();
    }

private:
    void append_event(DeviceAccessEventKind kind, const std::string& device_id,
                      const std::string& actor, const std::string& reason,
                      std::uint64_t now_epoch);

    std::string audience_;
    SignedGrantVerifier verifier_;
    std::map<std::string, DeviceRecord> devices_;
    std::map<std::string, DeviceAccessGrant> authorizations_;
    std::vector<DeviceAccessEvent> events_;
};

const char* device_access_event_kind_name(DeviceAccessEventKind kind) noexcept;

} // namespace falcon
