#pragma once

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace falcon::daemon::rpc {

/// JSON-RPC message identifier. Null identifiers are represented by the
/// message envelope because they are invalid for requests and reserved for
/// certain error responses.
struct RequestId {
    std::variant<std::int64_t, std::string> value;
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

/// Protocol-independent request to create a download task.
struct CreateTaskCommand {
    std::vector<std::string> sources;
    std::string output_directory;
    std::string output_filename;
    std::uint32_t max_connections_per_source = 0;
};

/// Protocol-independent acknowledgement returned by a remote task service.
struct CreateTaskResult { std::string task_id; };

} // namespace falcon::daemon::rpc
