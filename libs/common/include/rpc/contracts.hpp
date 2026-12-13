#pragma once

#include <cstdint>
#include <optional>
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

/// Protocol-independent remote task state. Optional counters distinguish an
/// unavailable field from a real zero reported by the remote service.
struct TaskState {
    std::string task_id;
    std::string state;
    std::uint64_t total_bytes = 0;
    std::uint64_t completed_bytes = 0;
    std::uint64_t download_bytes_per_second = 0;
    std::optional<std::uint64_t> peer_count;
};

/// falcon.onProgress payload. progress is a fraction in [0, 1];
/// byte counters and speed are exact integer values independent of JSON.
struct TaskProgressNotification {
    std::string task_id;
    std::optional<std::string> state;
    double progress = 0.0;
    std::uint64_t total_bytes = 0;
    std::uint64_t completed_bytes = 0;
    std::uint64_t download_bytes_per_second = 0;
};

} // namespace falcon::daemon::rpc
