#pragma once

#include <falcon/protocol_registry.hpp>

#include <string>
#include <vector>

namespace falcon {

struct BuiltinProtocolInfo {
    std::string protocol;
    std::string display_name;
    std::vector<std::string> schemes;
    bool compiled_in = false;
    bool registry_integrated = false;
};

/**
 * Register built-in protocol handlers into the given ProtocolRegistry.
 */
void register_builtin_protocol_handlers(ProtocolRegistry& registry);

/**
 * Describe built-in protocol support compiled into the current binary.
 */
std::vector<BuiltinProtocolInfo> describe_builtin_protocols();

} // namespace falcon
