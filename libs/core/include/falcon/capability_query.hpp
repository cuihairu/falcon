#pragma once

#include "exceptions.hpp"
#include "instance_config.hpp"

#include <memory>
#include <set>
#include <string>

namespace falcon {

/// Ordered layers evaluated for every capability query. The first layer that
/// denies a request owns the reason surfaced to callers and diagnostics.
enum class CapabilityLayer { Build, InstancePolicy, TaskAuthorization, Effective };

[[nodiscard]] const char* capability_layer_name(CapabilityLayer layer) noexcept;

struct CapabilityRequest {
    /// Capability identifier, e.g. "protocol:http", "p2p.announce",
    /// "media", "persistence.sqlite", "official_network".
    std::string capability;
    /// Optional URL whose scheme determines "protocol:<scheme>".
    std::string url;
    /// Optional protocol hint from DownloadOptions.
    std::string protocol_hint;
};

struct CapabilityDecision {
    bool allowed = false;
    CapabilityLayer denied_by = CapabilityLayer::Effective;
    /// Stable reason code: allowed, not_compiled, policy_disabled, not_authorized.
    std::string reason_code = "allowed";
    std::string message;
};

/// Host-level network policy applied when a URL is evaluated. When
/// block_official_network is set, only allowed_hosts (case-insensitive exact
/// hostnames) may be used for task URLs; all other hosts are rejected before
/// any handler or socket is created.
struct CapabilityNetworkPolicy {
    bool block_official_network = false;
    std::set<std::string> allowed_hosts;
};

/// Exception raised when a task is submitted for a denied capability.
/// Carries the full layered decision so RPC/UI can surface the exact layer.
class CapabilityDeniedException : public FalconException {
public:
    explicit CapabilityDeniedException(CapabilityDecision decision);
    [[nodiscard]] const CapabilityDecision& decision() const noexcept;

private:
    CapabilityDecision decision_;
};

/// Layered capability authority shared between capability queries and task
/// admission. Task creation consults the same authority so a registered
/// handler or crafted request cannot bypass build or instance policy.
class CapabilityPolicy {
public:
    explicit CapabilityPolicy(
        InstanceConfigCapabilities build = {},
        std::set<std::string> disabled_capabilities = {},
        bool require_task_authorization = false);

    /// Overload with host-level official-network blocking; the 3-argument
    /// constructor remains intact for API compatibility.
    CapabilityPolicy(InstanceConfigCapabilities build,
                     std::set<std::string> disabled_capabilities,
                     bool require_task_authorization,
                     CapabilityNetworkPolicy network);

    [[nodiscard]] const InstanceConfigCapabilities& build_capabilities() const noexcept;
    [[nodiscard]] CapabilityDecision query(
        const CapabilityRequest& request,
        const std::set<std::string>& task_grants = {}) const;

    /// Admission gate invoked by DownloadEngine::add_task/_as_id.
    [[nodiscard]] CapabilityDecision authorize_task_url(
        const std::string& url, const std::string& protocol_hint,
        const std::set<std::string>& task_grants = {}) const;

private:
    InstanceConfigCapabilities build_;
    std::set<std::string> disabled_;
    bool require_task_authorization_;
    CapabilityNetworkPolicy network_;
};

[[nodiscard]] std::string capability_for_url(const std::string& url,
                                             const std::string& protocol_hint = {});
[[nodiscard]] std::string capability_host(const std::string& url);

}  // namespace falcon
