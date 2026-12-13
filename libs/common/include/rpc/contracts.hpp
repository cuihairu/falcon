#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace falcon::daemon::rpc {

/// JSON-RPC message identifier. Null identifiers are represented by the
/// message envelope because they are invalid for requests and reserved for
/// certain error responses.
struct RequestId {
    std::variant<std::int64_t, std::string> value;
};

/// aria2-compatible task identifier. Validation and conversion to an engine
/// TaskId are performed at the protocol boundary.
struct Gid {
    std::string value;

    friend bool operator==(const Gid& lhs, const Gid& rhs) {
        return lhs.value == rhs.value;
    }
};

struct RpcFailure {
    enum class Kind {
        Transport,
        Decode,
        Protocol,
        Business,
    };

    Kind kind = Kind::Protocol;
    int code = 0;
    std::string message;
};

template <typename T>
using RpcResult = std::variant<T, RpcFailure>;

/// Typed declaration for one JSON-RPC method.
template <typename ParamsT, typename ResultT>
struct MethodContract {
    using Params = ParamsT;
    using Result = ResultT;
};

struct AddUriOptions {
    std::string directory;
    std::string filename;
    std::uint32_t max_connections_per_server = 0;
};

struct AddUriParams {
    std::vector<std::string> uris;
    AddUriOptions options;
};

struct AddUriMethod : MethodContract<AddUriParams, Gid> {
    static constexpr std::string_view name = "aria2.addUri";
};

struct TellStatusParams {
    Gid gid;
};

struct TaskStatusResult {
    Gid gid;
    std::string status;
    std::uint64_t total_bytes = 0;
    std::uint64_t completed_bytes = 0;
    std::uint64_t download_speed_bytes_per_second = 0;
};

struct TellStatusMethod : MethodContract<TellStatusParams, TaskStatusResult> {
    static constexpr std::string_view name = "aria2.tellStatus";
};

} // namespace falcon::daemon::rpc
