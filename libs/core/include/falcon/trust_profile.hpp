/**
 * @file trust_profile.hpp
 * @brief SDK-019 separate hosted / self-hosted trust profiles
 *
 * Keeps hosted and self-hosted deployment trust roots, authorized endpoints and
 * catalog trust anchors strictly disjoint. A self-hosted profile derives a
 * SDK-007 CapabilityNetworkPolicy that blocks all official endpoints before
 * any handler or socket is created.
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <falcon/capability_query.hpp>
#include <falcon/signed_grant.hpp>

namespace falcon {

enum class DeploymentMode : std::uint8_t {
    Hosted,
    SelfHosted,
};

/// Official endpoints that self-hosted deployments must never contact.
inline const std::vector<std::string>& sdk_official_endpoints() {
    static const std::vector<std::string> kEndpoints = {
        "falcon.example",
        "api.falcon.example",
        "cdn.falcon.example",
        "rendezvous.falcon.example",
        "update.falcon.example",
    };
    return kEndpoints;
}

/// Trust anchors reserved for the hosted control plane.
inline const std::vector<std::string>& sdk_hosted_only_anchors() {
    static const std::vector<std::string> kAnchors = {
        "falcon-hosted-ca",
        "falcon-hosted-catalog-root",
        "falcon-hosted-device-issuer",
    };
    return kAnchors;
}

[[nodiscard]] bool is_sdk_official_endpoint(const std::string& host);
[[nodiscard]] const char* deployment_mode_name(DeploymentMode mode) noexcept;

struct TrustProfile {
    DeploymentMode mode = DeploymentMode::SelfHosted;
    std::string profile_id;
    std::vector<std::string> allowed_endpoints;
    std::vector<std::string> trusted_issuers;
    std::vector<std::string> trusted_catalog_roots;
    std::uint64_t updated_at_epoch = 0;
};

class TrustProfileRegistry {
public:
    bool register_profile(const TrustProfile& profile, std::string& error);
    bool select(DeploymentMode mode, const std::string& profile_id,
                TrustProfile& out, std::string& error) const;
    bool authorize_endpoint(DeploymentMode mode, const std::string& profile_id,
                            const std::string& host, std::string& error) const;
    bool authorize_issuer(DeploymentMode mode, const std::string& profile_id,
                          const std::string& issuer, std::string& error) const;
    [[nodiscard]] std::size_t profile_count() const noexcept {
        return profiles_.size();
    }

private:
    using ProfileKey = std::pair<DeploymentMode, std::string>;
    std::map<ProfileKey, TrustProfile> profiles_;
};

/// Derive SDK-007's host-level admission policy from a self-hosted profile.
CapabilityNetworkPolicy make_self_hosted_network_policy(
    const TrustProfile& profile);

} // namespace falcon
