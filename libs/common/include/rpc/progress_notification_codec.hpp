#pragma once

#include <rpc/contracts.hpp>

#include <nlohmann/json.hpp>

namespace falcon::daemon::rpc {

/// Encode the existing wire form: params is a one-element array, byte counts
/// are decimal strings, and progress is a 0..1 JSON number.
nlohmann::json encode_progress_notification_params(
    const TaskProgressNotification& notification);

/// Decode falcon.onProgress params. Unknown object fields are ignored for
/// forward compatibility; malformed notifications produce Decode failures.
RpcResult<TaskProgressNotification> decode_progress_notification_params(
    const nlohmann::json& params);

} // namespace falcon::daemon::rpc
