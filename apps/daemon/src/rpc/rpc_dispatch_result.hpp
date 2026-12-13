#pragma once

#include <nlohmann/json.hpp>

#include <string>
#include <variant>

namespace falcon::daemon::rpc {

/// Method-level failure kept outside JSON so successful provider payloads may
/// freely contain a property named "error".
struct RpcDispatchFailure {
    int code = -32603;
    std::string message;
};

using RpcDispatchOutcome = std::variant<nlohmann::json, RpcDispatchFailure>;

} // namespace falcon::daemon::rpc
