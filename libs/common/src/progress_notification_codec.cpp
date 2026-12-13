#include <rpc/progress_notification_codec.hpp>

#include <charconv>
#include <cmath>
#include <string>

namespace falcon::daemon::rpc {
namespace {

RpcFailure decode_failure(const std::string& message) {
    return {RpcFailure::Kind::Decode, -32603, message};
}

bool parse_unsigned(const nlohmann::json& value, std::uint64_t& out) {
    if (value.is_number_unsigned()) {
        out = value.get<std::uint64_t>();
        return true;
    }
    if (value.is_number_integer()) {
        const auto signed_value = value.get<std::int64_t>();
        if (signed_value < 0) return false;
        out = static_cast<std::uint64_t>(signed_value);
        return true;
    }
    if (!value.is_string()) return false;

    const auto text = value.get<std::string>();
    if (text.empty()) return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), out);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

} // namespace

nlohmann::json encode_progress_notification_params(
    const TaskProgressNotification& notification) {
    nlohmann::json entry{
        {"gid", notification.task_id},
        {"progress", notification.progress},
        {"totalLength", std::to_string(notification.total_bytes)},
        {"completedLength", std::to_string(notification.completed_bytes)},
        {"downloadSpeed",
         std::to_string(notification.download_bytes_per_second)}};
    if (notification.state) entry["status"] = *notification.state;
    return nlohmann::json::array({std::move(entry)});
}

RpcResult<TaskProgressNotification> decode_progress_notification_params(
    const nlohmann::json& params) {
    if (!params.is_array() || params.size() != 1 || !params[0].is_object()) {
        return decode_failure("falcon.onProgress params must contain one object");
    }

    const auto& entry = params[0];
    const auto gid = entry.find("gid");
    const auto progress = entry.find("progress");
    const auto total = entry.find("totalLength");
    const auto completed = entry.find("completedLength");
    const auto speed = entry.find("downloadSpeed");
    if (gid == entry.end() || !gid->is_string() || gid->get<std::string>().empty()) {
        return decode_failure("falcon.onProgress gid must be a non-empty string");
    }
    if (progress == entry.end() || !progress->is_number()) {
        return decode_failure("falcon.onProgress progress must be a number");
    }

    TaskProgressNotification result;
    result.task_id = gid->get<std::string>();
    result.progress = progress->get<double>();
    if (!std::isfinite(result.progress) || result.progress < 0.0 ||
        result.progress > 1.0) {
        return decode_failure("falcon.onProgress progress must be between 0 and 1");
    }
    if (total == entry.end() || !parse_unsigned(*total, result.total_bytes)) {
        return decode_failure("falcon.onProgress totalLength must be an unsigned integer");
    }
    if (completed == entry.end() ||
        !parse_unsigned(*completed, result.completed_bytes)) {
        return decode_failure("falcon.onProgress completedLength must be an unsigned integer");
    }
    if (speed == entry.end() ||
        !parse_unsigned(*speed, result.download_bytes_per_second)) {
        return decode_failure("falcon.onProgress downloadSpeed must be an unsigned integer");
    }
    if (const auto state = entry.find("status"); state != entry.end()) {
        if (!state->is_string()) {
            return decode_failure("falcon.onProgress status must be a string");
        }
        result.state = state->get<std::string>();
    }
    return result;
}

} // namespace falcon::daemon::rpc
