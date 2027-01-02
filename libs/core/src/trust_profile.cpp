/**
 * @file trust_profile.cpp
 * @brief SDK-019 hosted/self-hosted trust profile separation
 */

#include <falcon/trust_profile.hpp>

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

std::string normalize_host(std::string host) {
    host = lowercase(std::move(host));
    while (!host.empty() && host.back() == '.') host.pop_back();
    return host;
}

bool contains(const std::vector<std::string>& values,
              const std::string& needle) {
    return std::find(values.begin(), values.end(), needle) != values.end();
}

bool contains_normalized(const std::vector<std::string>& values,
                         const std::string& host) {
    const std::string needle = normalize_host(host);
    return std::any_of(values.begin(), values.end(),
                       [&](const std::string& candidate) {
                           return normalize_host(candidate) == needle;
                       });
}

} // namespace

bool is_sdk_official_endpoint(const std::string& host) {
    const std::string needle = normalize_host(host);
    if (needle.empty()) return false;
    for (const auto& official : sdk_official_endpoints()) {
        const std::string domain = normalize_host(official);
        if (needle == domain) return true;
        if (needle.size() > domain.size() &&
            needle.compare(needle.size() - domain.size(), domain.size(),
                           domain) == 0 &&
            needle[needle.size() - domain.size() - 1] == '.') {
            return true;
        }
    }
    return false;
}

const char* deployment_mode_name(DeploymentMode mode) noexcept {
    switch (mode) {
        case DeploymentMode::Hosted: return "hosted";
        case DeploymentMode::SelfHosted: return "self-hosted";
    }
    return "unknown";
}

bool TrustProfileRegistry::register_profile(const TrustProfile& profile,
                                            std::string& error) {
    if (profile.profile_id.empty() || profile.updated_at_epoch == 0 ||
        profile.allowed_endpoints.empty() || profile.trusted_issuers.empty() ||
        profile.trusted_catalog_roots.empty()) {
        error = "invalid_trust_profile";
        return false;
    }
    for (const auto& host : profile.allowed_endpoints) {
        if (normalize_host(host).empty()) {
            error = "invalid_profile_endpoint";
            return false;
        }
    }
    for (const auto& issuer : profile.trusted_issuers) {
        if (issuer.empty()) {
            error = "invalid_profile_issuer";
            return false;
        }
    }
    for (const auto& root : profile.trusted_catalog_roots) {
        if (root.empty()) {
            error = "invalid_profile_catalog_root";
            return false;
        }
    }
    const bool id_used = std::any_of(profiles_.begin(), profiles_.end(),
        [&](const auto& entry) {
            return entry.first.second == profile.profile_id;
        });
    if (id_used) {
        error = "duplicate_profile_id";
        return false;
    }

    if (profile.mode == DeploymentMode::SelfHosted) {
        for (const auto& host : profile.allowed_endpoints) {
            if (is_sdk_official_endpoint(host)) {
                error = "official_endpoint_in_self_hosted";
                return false;
            }
        }
        for (const auto& anchor : profile.trusted_issuers) {
            if (contains(sdk_hosted_only_anchors(), anchor)) {
                error = "hosted_anchor_in_self_hosted";
                return false;
            }
        }
        for (const auto& root : profile.trusted_catalog_roots) {
            if (contains(sdk_hosted_only_anchors(), root)) {
                error = "hosted_anchor_in_self_hosted";
                return false;
            }
        }
    } else {
        bool has_hosted_anchor = false;
        for (const auto& anchor : profile.trusted_issuers) {
            if (contains(sdk_hosted_only_anchors(), anchor)) {
                has_hosted_anchor = true;
                break;
            }
        }
        if (!has_hosted_anchor) {
            error = "hosted_profile_requires_hosted_anchor";
            return false;
        }
    }

    profiles_.emplace(std::make_pair(profile.mode, profile.profile_id), profile);
    error.clear();
    return true;
}

bool TrustProfileRegistry::select(DeploymentMode mode,
                                  const std::string& profile_id,
                                  TrustProfile& out,
                                  std::string& error) const {
    const auto it = profiles_.find(std::make_pair(mode, profile_id));
    if (it != profiles_.end()) {
        out = it->second;
        error.clear();
        return true;
    }
    const bool exists_other_mode = std::any_of(
        profiles_.begin(), profiles_.end(),
        [&](const auto& entry) { return entry.first.second == profile_id; });
    error = exists_other_mode ? "profile_mode_mismatch" : "unknown_profile";
    return false;
}

bool TrustProfileRegistry::authorize_endpoint(DeploymentMode mode,
                                              const std::string& profile_id,
                                              const std::string& host,
                                              std::string& error) const {
    TrustProfile profile;
    if (!select(mode, profile_id, profile, error)) return false;
    if (mode == DeploymentMode::SelfHosted && is_sdk_official_endpoint(host)) {
        error = "official_endpoint_blocked";
        return false;
    }
    if (!contains_normalized(profile.allowed_endpoints, host)) {
        error = "endpoint_not_allowed";
        return false;
    }
    error.clear();
    return true;
}

bool TrustProfileRegistry::authorize_issuer(DeploymentMode mode,
                                            const std::string& profile_id,
                                            const std::string& issuer,
                                            std::string& error) const {
    TrustProfile profile;
    if (!select(mode, profile_id, profile, error)) return false;
    if (mode == DeploymentMode::SelfHosted &&
        contains(sdk_hosted_only_anchors(), issuer)) {
        error = "hosted_anchor_in_self_hosted";
        return false;
    }
    if (!contains(profile.trusted_issuers, issuer)) {
        error = "issuer_not_trusted";
        return false;
    }
    error.clear();
    return true;
}

CapabilityNetworkPolicy make_self_hosted_network_policy(
    const TrustProfile& profile) {
    CapabilityNetworkPolicy policy;
    policy.block_official_network = true;
    for (const auto& host : profile.allowed_endpoints) {
        const std::string normalized = normalize_host(host);
        if (!normalized.empty() && !is_sdk_official_endpoint(normalized)) {
            policy.allowed_hosts.insert(normalized);
        }
    }
    return policy;
}  // GCOVR_EXCL_LINE

} // namespace falcon
