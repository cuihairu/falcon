#include "falcon/session_roles.hpp"

#include <set>

namespace falcon {

namespace {

const char* kRoleNames[] = {"discovery", "download", "announce", "upload"};

}  // namespace

const char* session_role_name(SessionRole role) noexcept {
    const auto index = static_cast<std::size_t>(role);
    return index < sizeof(kRoleNames) / sizeof(kRoleNames[0])
               ? kRoleNames[index]
               : "unknown";
}

std::string session_role_capability(SessionRole role) {
    switch (role) {
        case SessionRole::Discovery: return "p2p.discovery";
        case SessionRole::Download: return "role.download";
        case SessionRole::Announce: return "p2p.announce";
        case SessionRole::Upload: return "p2p.upload";
    }
    return "role.unknown";
}

bool session_role_listening_required(const SessionRoles& roles) noexcept {
    return roles.discovery || roles.announce || roles.upload;
}

SessionRoleValidation validate_session_roles(
    const SessionRoles& roles,
    const InstanceConfigCapabilities& build) {
    SessionRoleValidation result;
    if (roles.download && build.enabled_protocols.empty()) {
        result.diagnostics.push_back(
            {"missing_dependency", "download",
             "download role requested but no protocols are compiled in"});
    }
    if (!build.p2p_enabled) {
        struct RoleFlag { const char* name; bool enabled; };
        const RoleFlag flags[] = {{"discovery", roles.discovery},
                                  {"announce", roles.announce},
                                  {"upload", roles.upload}};
        for (const auto& flag : flags) {
            if (flag.enabled) {
                result.diagnostics.push_back(
                    {"missing_dependency", flag.name,
                     std::string("role '") + flag.name +
                         "' requires P2P support in this SDK build"});
            }
        }
    }
    return result;
}

std::shared_ptr<CapabilityPolicy> make_session_role_policy(
    const SessionRoles& roles,
    const InstanceConfigCapabilities& build,
    CapabilityNetworkPolicy network) {
    std::set<std::string> disabled;
    if (!roles.discovery) disabled.insert("p2p.discovery");
    if (!roles.download) disabled.insert("protocol:*");
    if (!roles.announce) disabled.insert("p2p.announce");
    if (!roles.upload) disabled.insert("p2p.upload");
    return std::make_shared<CapabilityPolicy>(build, std::move(disabled), false,
                                              std::move(network));
}

}  // namespace falcon
