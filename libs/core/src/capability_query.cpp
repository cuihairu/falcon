#include "falcon/capability_query.hpp"

#include <algorithm>
#include <cctype>

namespace falcon {

namespace {

const char* kLayerNames[] = {"build", "instance_policy", "task_authorization",
                             "effective"};

std::string to_lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

std::string prefix_wildcard(const std::string& capability) {
    const auto dot = capability.find('.');
    if (dot != std::string::npos) return capability.substr(0, dot) + ".*";
    const auto colon = capability.find(':');
    if (colon != std::string::npos) return capability.substr(0, colon) + ":*";
    return {};
}

bool set_allows(const std::set<std::string>& values, const std::string& capability) {
    if (values.count("*") || values.count(capability)) return true;
    const std::string wildcard = prefix_wildcard(capability);
    return !wildcard.empty() && values.count(wildcard) != 0;
}

CapabilityDecision deny(CapabilityLayer layer, const std::string& code,
                        const std::string& message) {
    return CapabilityDecision{false, layer, code, message};
}

}  // namespace

const char* capability_layer_name(CapabilityLayer layer) noexcept {
    const auto index = static_cast<std::size_t>(layer);
    return index < sizeof(kLayerNames) / sizeof(kLayerNames[0])
               ? kLayerNames[index]
               : "unknown";
}

CapabilityDeniedException::CapabilityDeniedException(CapabilityDecision decision)
    : FalconException(std::string("capability denied at ") +
                      capability_layer_name(decision.denied_by) + " (" +
                      decision.reason_code + "): " + decision.message),
      decision_(std::move(decision)) {}

const CapabilityDecision& CapabilityDeniedException::decision() const noexcept {
    return decision_;
}

std::string capability_for_url(const std::string& url,
                               const std::string& protocol_hint) {
    std::string scheme;
    const auto pos = url.find("://");
    if (pos != std::string::npos) {
        scheme = to_lower(url.substr(0, pos));
    } else if (!protocol_hint.empty()) {
        scheme = to_lower(protocol_hint);
    }
    while (!scheme.empty() && !std::isalnum(static_cast<unsigned char>(scheme.front()))) {
        scheme.erase(scheme.begin());
    }
    return "protocol:" + scheme;
}

std::string capability_host(const std::string& url) {
    const auto scheme_end = url.find("://");
    if (scheme_end == std::string::npos) return {};
    std::size_t begin = scheme_end + 3;
    const auto userinfo_end = url.find('@', begin);
    if (userinfo_end != std::string::npos) begin = userinfo_end + 1;
    std::size_t end = begin;
    while (end < url.size() && url[end] != '/' && url[end] != ':' &&
           url[end] != '?' && url[end] != '#') {
        ++end;
    }
    return to_lower(url.substr(begin, end - begin));
}

CapabilityPolicy::CapabilityPolicy(InstanceConfigCapabilities build,
                                   std::set<std::string> disabled_capabilities,
                                   bool require_task_authorization)
    : CapabilityPolicy(std::move(build), std::move(disabled_capabilities),
                       require_task_authorization, CapabilityNetworkPolicy{}) {}

CapabilityPolicy::CapabilityPolicy(InstanceConfigCapabilities build,
                                   std::set<std::string> disabled_capabilities,
                                   bool require_task_authorization,
                                   CapabilityNetworkPolicy network)
    : build_(std::move(build)),
      disabled_(std::move(disabled_capabilities)),
      require_task_authorization_(require_task_authorization),
      network_(std::move(network)) {}

const InstanceConfigCapabilities& CapabilityPolicy::build_capabilities() const noexcept {
    return build_;
}

CapabilityDecision CapabilityPolicy::query(
    const CapabilityRequest& request,
    const std::set<std::string>& task_grants) const {
    const std::string capability = request.capability.empty()
        ? capability_for_url(request.url, request.protocol_hint)
        : request.capability;

    // Layer 1: build-time capability.
    if (capability.rfind("protocol:", 0) == 0) {
        const std::string scheme = capability.substr(9);
        if (build_.enabled_protocols.count(scheme) == 0) {
            return deny(CapabilityLayer::Build, "not_compiled",
                        "protocol '" + scheme + "' is not compiled into this SDK build");
        }
    } else if (capability == "p2p" || capability.rfind("p2p.", 0) == 0 ||
               capability == "network.lan") {
        if (!build_.p2p_enabled) {
            return deny(CapabilityLayer::Build, "not_compiled",
                        "capability '" + capability + "' is not compiled into this SDK build");
        }
    } else if (capability == "media" || capability.rfind("media.", 0) == 0) {
        if (!build_.media_enabled) {
            return deny(CapabilityLayer::Build, "not_compiled",
                        "media capability is not compiled into this SDK build");
        }
    } else if (capability == "persistence.sqlite" && !build_.sqlite_persistence) {
        return deny(CapabilityLayer::Build, "not_compiled",
                    "SQLite persistence is not compiled into this SDK build");
    }

    // Layer 2: instance policy; supports exact and prefix wildcard deny rules.
    const bool download_role_denied =
        capability == "role.download" && set_allows(disabled_, "protocol:*");
    if (download_role_denied || set_allows(disabled_, capability)) {
        return deny(CapabilityLayer::InstancePolicy, "policy_disabled",
                    "capability '" + capability + "' is disabled by instance policy");
    }
    if (network_.block_official_network && !request.url.empty()) {
        const std::string host = capability_host(request.url);
        bool host_allowed = false;
        for (const auto& allowed : network_.allowed_hosts) {
            if (to_lower(allowed) == host) {
                host_allowed = true;
                break;
            }
        }
        if (!host_allowed) {
            return deny(CapabilityLayer::InstancePolicy, "official_network_blocked",
                        "host '" + host +
                            "' is outside the self-owned source allowlist");
        }
    }

    // Layer 3: per-task authorization.
    const bool download_role_authorized =
        capability == "role.download" && set_allows(task_grants, "protocol:*");
    if (require_task_authorization_ && !download_role_authorized &&
        !set_allows(task_grants, capability)) {
        return deny(CapabilityLayer::TaskAuthorization, "not_authorized",
                    "task is not authorized for capability '" + capability + "'");
    }

    return CapabilityDecision{true, CapabilityLayer::Effective, "allowed",
                              "capability '" + capability + "' is allowed"};
}

CapabilityDecision CapabilityPolicy::authorize_task_url(
    const std::string& url, const std::string& protocol_hint,
    const std::set<std::string>& task_grants) const {
    if (url.empty()) {
        return deny(CapabilityLayer::Build, "invalid_url", "empty task URL");
    }
    return query(CapabilityRequest{capability_for_url(url, protocol_hint), url,
                                   protocol_hint},
                 task_grants);
}

}  // namespace falcon
