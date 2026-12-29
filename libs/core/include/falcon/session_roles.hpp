#pragma once

#include "capability_query.hpp"
#include "instance_config.hpp"

#include <memory>
#include <string>
#include <vector>

namespace falcon {

/// Independent switches for the four network roles of an SDK instance.
/// Download-only (discovery=false, download=true, announce=false,
/// upload=false) must never open a listening socket.
struct SessionRoles {
    bool discovery = false;
    bool download = true;
    bool announce = false;
    bool upload = false;
};

enum class SessionRole { Discovery, Download, Announce, Upload };

[[nodiscard]] const char* session_role_name(SessionRole role) noexcept;
[[nodiscard]] std::string session_role_capability(SessionRole role);

/// True when any role requires accepting inbound connections / listening.
[[nodiscard]] bool session_role_listening_required(const SessionRoles& roles) noexcept;

struct SessionRoleDiagnostic {
    std::string code;
    std::string field;
    std::string message;
};

struct SessionRoleValidation {
    std::vector<SessionRoleDiagnostic> diagnostics;
    [[nodiscard]] bool ok() const noexcept { return diagnostics.empty(); }
};

/// Validate role switches against build capabilities (discovery, announce and
/// upload require P2P support; download requires at least one protocol).
[[nodiscard]] SessionRoleValidation validate_session_roles(
    const SessionRoles& roles,
    const InstanceConfigCapabilities& build = {});

/// Derive a CapabilityPolicy that enforces the role switches. The resulting
/// policy denies disabled roles at the InstancePolicy layer; passing a network
/// policy allows self-owned source allowlists to be combined with roles.
[[nodiscard]] std::shared_ptr<CapabilityPolicy> make_session_role_policy(
    const SessionRoles& roles,
    const InstanceConfigCapabilities& build = {},
    CapabilityNetworkPolicy network = {});

}  // namespace falcon
