#include "rpc/rpc_snapshots.hpp"

#include <cstdlib>

namespace falcon::daemon::rpc {

namespace {

/// RPC 的字节数字段是十进制字符串；空值/非数字按 0 处理
std::uint64_t parse_u64(const nlohmann::json& obj, const char* key) {
    const auto it = obj.find(key);
    if (it == obj.end() || it->is_null()) return 0;
    if (it->is_number_unsigned()) return it->get<std::uint64_t>();
    if (it->is_number_integer()) {
        const auto v = it->get<std::int64_t>();
        return v > 0 ? static_cast<std::uint64_t>(v) : 0;
    }
    if (it->is_string()) {
        try {
            const auto v = std::stoull(it->get<std::string>());
            return v;
        } catch (const std::exception&) {
            return 0;
        }
    }
    return 0;
}

std::string first_file_path(const nlohmann::json& status) {
    const auto files = status.find("files");
    if (files == status.end() || !files->is_array() || files->empty()) return {};
    return files->front().value("path", std::string{});
}

std::string first_uri(const nlohmann::json& status) {
    const auto files = status.find("files");
    if (files != status.end() && files->is_array() && !files->empty()) {
        const auto& file = files->front();
        const auto uris = file.find("uris");
        if (uris != file.end() && uris->is_array() && !uris->empty()) {
            return uris->front().value("uri", std::string{});
        }
    }
    // tellStatus 精简视图可能没有 files/uris，回退到扩展字段
    return status.value("url", std::string{});
}

} // namespace

bool TaskSnapshot::is_finished() const noexcept {
    switch (status) {
        case falcon::TaskStatus::Completed:
        case falcon::TaskStatus::Failed:
        case falcon::TaskStatus::Cancelled:
            return true;
        default:
            return false;
    }
}

TaskSnapshot snapshot_from_core_task(const falcon::TaskSnapshot& task) {
    TaskSnapshot snap;
    snap.id = task.key.task_id;
    snap.url = task.url;
    snap.output_path = task.output_path;
    snap.status = task.status;
    snap.progress = static_cast<double>(task.progress);
    snap.total_bytes = task.total_bytes;
    snap.downloaded_bytes = task.downloaded_bytes;
    snap.speed = task.speed;
    snap.error_message = task.error_message;
    snap.priority = task.priority;

    const auto& seed = task.seed_info;
    snap.seed_uploaded_bytes = seed.uploaded_bytes;
    snap.upload_speed = seed.upload_speed;
    snap.upload_active = seed.upload_active;
    snap.seed_downloaded_bytes = seed.downloaded_bytes;
    snap.seed_total_size = seed.total_size;
    snap.seeded_seconds = seed.seeded_seconds;
    snap.seeding_active = seed.seeding_active;
    snap.seed_stop_reason = seed.stop_reason;

    const auto& peers = task.peer_counts;
    snap.num_seeders = peers.seeders;
    snap.num_connections = peers.connections;
    snap.num_dht = peers.dht;
    snap.num_tracker = peers.tracker;
    snap.num_pex = peers.pex;
    snap.connection_rows = peers.connection_rows;
    // Single-source HTTP tasks have no peer table; publish the real source URL
    // so the connection detail view never has to fall back to demo rows.
    if (snap.connection_rows.empty() &&
        (task.status == falcon::TaskStatus::Downloading ||
         task.status == falcon::TaskStatus::Preparing) &&
        (task.url.rfind("http://", 0) == 0 ||
         task.url.rfind("https://", 0) == 0)) {
        falcon::ConnectionRow row;
        row.endpoint = task.url;
        row.client = "HTTP";
        row.source = "mirror";
        row.status = "active";
        row.downloaded = task.downloaded_bytes;
        row.progress = task.total_bytes > 0
                           ? static_cast<double>(task.downloaded_bytes) /
                                 static_cast<double>(task.total_bytes)
                           : 0.0;
        snap.connection_rows.push_back(std::move(row));
    }

    if (task.verification) {
        TaskSnapshot::VerificationSnapshot verification;
        verification.algorithm = task.verification->algorithm;
        verification.expected = task.verification->expected_hash;
        verification.calculated = task.verification->calculated_hash;
        switch (task.verification->status) {
            case falcon::VerificationStatus::InProgress:
                verification.status = TaskSnapshot::VerificationSnapshot::Status::InProgress;
                break;
            case falcon::VerificationStatus::Passed:
                verification.status = TaskSnapshot::VerificationSnapshot::Status::Passed;
                break;
            case falcon::VerificationStatus::Failed:
                verification.status = TaskSnapshot::VerificationSnapshot::Status::Failed;
                break;
        }
        snap.verification = std::move(verification);
    }
    if (task.completed_at_epoch > 0) {
        snap.completed_at = static_cast<std::uint64_t>(task.completed_at_epoch);
    }
    return snap;
}

std::optional<falcon::TaskStatus> task_status_from_rpc_string(const std::string& s) {
    if (s == "active") return falcon::TaskStatus::Downloading;
    if (s == "waiting") return falcon::TaskStatus::Pending;
    if (s == "paused") return falcon::TaskStatus::Paused;
    if (s == "complete") return falcon::TaskStatus::Completed;
    if (s == "error") return falcon::TaskStatus::Failed;
    if (s == "removed") return falcon::TaskStatus::Cancelled;
    return std::nullopt;
}

std::optional<falcon::TaskId> task_id_from_gid(const std::string& gid) {
    std::string s = gid;
    if (s.rfind("0x", 0) == 0 || s.rfind("0X", 0) == 0) {
        s = s.substr(2);
    }
    if (s.empty() || s.size() > 16) return std::nullopt;
    for (char c : s) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return std::nullopt;
    }
    try {
        const auto value = std::stoull(s, nullptr, 16);
        if (value == 0) return std::nullopt;
        return static_cast<falcon::TaskId>(value);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::optional<TaskSnapshot> snapshot_from_status_json(const nlohmann::json& status) {
    if (!status.is_object()) return std::nullopt;

    auto id = task_id_from_gid(status.value("gid", std::string{}));
    if (!id) return std::nullopt;

    auto status_value = task_status_from_rpc_string(status.value("status", std::string{}));
    if (!status_value) return std::nullopt;

    TaskSnapshot snap;
    snap.id = *id;
    snap.status = *status_value;
    snap.url = first_uri(status);
    snap.output_path = first_file_path(status);
    snap.total_bytes = parse_u64(status, "totalLength");
    snap.downloaded_bytes = parse_u64(status, "completedLength");
    snap.speed = parse_u64(status, "downloadSpeed");
    snap.error_message = status.value("errorMessage", std::string{});

    const auto total = static_cast<double>(snap.total_bytes);
    snap.progress = total > 0.0
        ? static_cast<double>(snap.downloaded_bytes) / total
        : (snap.status == falcon::TaskStatus::Completed ? 1.0 : 0.0);

    const auto prio = status.find("priority");
    if (prio != status.end() && prio->is_number_integer()) {
        const auto v = prio->get<int>();
        if (v >= 0 && v <= 3) snap.priority = static_cast<falcon::TaskPriority>(v);
    }

    // Falcon 扩展字段：做种计量快照（BitTorrent；非 BT 任务/旧版 daemon 缺省恒零）
    snap.seed_uploaded_bytes = parse_u64(status, "seedUploadedBytes");
    snap.upload_speed = parse_u64(status, "uploadSpeed");
    if (const auto it = status.find("uploadActive");
        it != status.end() && it->is_boolean()) {
        snap.upload_active = it->get<bool>();
    }
    snap.seed_downloaded_bytes = parse_u64(status, "seedDownloadedBytes");
    snap.seed_total_size = parse_u64(status, "seedTotalSize");
    if (const auto it = status.find("seededSeconds");
        it != status.end() && it->is_number()) {
        snap.seeded_seconds = it->get<double>();
    }
    if (const auto it = status.find("seedingActive");
        it != status.end() && it->is_boolean()) {
        snap.seeding_active = it->get<bool>();
    }
    if (const auto it = status.find("seedStopReason");
        it != status.end() && it->is_string()) {
        snap.seed_stop_reason = it->get<std::string>();
    }
    // Falcon 扩展字段：完成时刻（todo UI-DL-002；旧版 daemon 无此字段 = unset）
    if (const auto it = status.find("completedAt");
        it != status.end() && it->is_string()) {
        const auto v = parse_u64(status, "completedAt");
        if (v > 0) {
            snap.completed_at = v;
        }
    }
    // Falcon 扩展字段：协议层节点计数（todo UI-DL-004；RPC 同名
    // numSeeders/connections；字符串/数字双形态，缺省 = unset。
    // 0 是真实计数照收，只把字段缺席/null 当缺失）
    auto parse_optional_u64 = [](const nlohmann::json& obj, const char* key)
        -> std::optional<std::uint64_t> {
        const auto it = obj.find(key);
        if (it == obj.end() || it->is_null()) return std::nullopt;
        if (it->is_number_unsigned()) return it->get<std::uint64_t>();
        if (it->is_number_integer()) {
            const auto v = it->get<std::int64_t>();
            if (v < 0) return std::nullopt;  // 负数=形状非法，当缺失
            return static_cast<std::uint64_t>(v);
        }
        if (it->is_string()) {
            try {
                return std::stoull(it->get<std::string>());
            } catch (const std::exception&) {
                return std::nullopt;
            }
        }
        return std::nullopt;
    };
    snap.num_seeders = parse_optional_u64(status, "numSeeders");
    snap.num_connections = parse_optional_u64(status, "connections");
    snap.num_dht = parse_optional_u64(status, "dhtNodes");
    snap.num_tracker = parse_optional_u64(status, "trackerNodes");
    snap.num_pex = parse_optional_u64(status, "pexNodes");
    if (const auto it = status.find("connectionRows"); it != status.end()) {
        snap.connection_rows = connection_rows_from_json(*it);
    }

    // 文件校验组：接受 in_progress 以及终态；旧版 daemon/无校验源不发布
    // 状态字段时保持 unset。
    const auto vs_it = status.find("verificationStatus");
    if (vs_it != status.end() && vs_it->is_string()) {
        const std::string vs = vs_it->get<std::string>();
        if (vs == "in_progress" || vs == "passed" || vs == "failed") {
            TaskSnapshot::VerificationSnapshot v;
            if (vs == "in_progress") {
                v.status = TaskSnapshot::VerificationSnapshot::Status::InProgress;
            } else if (vs == "passed") {
                v.status = TaskSnapshot::VerificationSnapshot::Status::Passed;
            } else {
                v.status = TaskSnapshot::VerificationSnapshot::Status::Failed;
            }
            auto string_or_empty = [&status](const char* key) {
                const auto it = status.find(key);
                return (it != status.end() && it->is_string())
                           ? it->get<std::string>()
                           : std::string();
            };
            v.algorithm = string_or_empty("verificationAlgorithm");
            v.expected = string_or_empty("verificationExpected");
            v.calculated = string_or_empty("verificationCalculated");
            snap.verification = std::move(v);
        }
    }
    return snap;
}

std::optional<TaskState> task_state_from_rpc_json(const nlohmann::json& status) {
    if (!status.is_object()) return std::nullopt;
    const auto gid = status.find("gid");
    const auto state = status.find("status");
    if (gid == status.end() || !gid->is_string() ||
        state == status.end() || !state->is_string()) return std::nullopt;
    const auto id = task_id_from_gid(gid->get<std::string>());
    if (!id || !task_status_from_rpc_string(state->get<std::string>())) {
        return std::nullopt;
    }
    auto parse_counter_in = [](const nlohmann::json& source, const char* key,
                               std::uint64_t* value) -> bool {
        const auto it = source.find(key);
        if (it == source.end()) { *value = 0; return true; }
        if (it->is_string()) {
            const auto text = it->get<std::string>();
            if (text.empty() || text.front() == '-') return false;
            try {
                std::size_t used = 0;
                const auto parsed = std::stoull(text, &used);
                if (used != text.size()) return false;
                *value = parsed;
                return true;
            } catch (...) { return false; }
        }
        if (it->is_number_unsigned()) { *value = it->get<std::uint64_t>(); return true; }
        if (it->is_number_integer()) {
            const auto parsed = it->get<std::int64_t>();
            if (parsed < 0) return false;
            *value = static_cast<std::uint64_t>(parsed);
            return true;
        }
        return false;
    };
    auto parse_counter = [&status, &parse_counter_in](const char* key,
                                                      std::uint64_t* value) -> bool {
        return parse_counter_in(status, key, value);
    };
    TaskState result;
    result.task_id = gid->get<std::string>();
    result.state = state->get<std::string>();
    if (!parse_counter("totalLength", &result.total_bytes) ||
        !parse_counter("completedLength", &result.completed_bytes) ||
        !parse_counter("downloadSpeed", &result.download_bytes_per_second)) {
        return std::nullopt;
    }
    if (const auto peers = status.find("numSeeders"); peers != status.end()) {
        std::uint64_t value = 0;
        nlohmann::json one = {{"value", *peers}};
        if (!parse_counter_in(one, "value", &value)) return std::nullopt;
        result.peer_count = value;
    }
    return result;
}

std::vector<TaskSnapshot> snapshots_from_status_array(const nlohmann::json& array) {
    std::vector<TaskSnapshot> out;
    if (!array.is_array()) return out;
    out.reserve(array.size());
    for (const auto& entry : array) {
        if (auto snap = snapshot_from_status_json(entry)) {
            out.push_back(std::move(*snap));
        }
    }
    return out;
}

std::optional<GlobalStats> stats_from_global_stat_json(const nlohmann::json& stat) {
    if (!stat.is_object()) return std::nullopt;

    GlobalStats out;
    out.download_speed = parse_u64(stat, "downloadSpeed");
    const auto active = parse_u64(stat, "numActive");
    const auto waiting = parse_u64(stat, "numWaiting");
    const auto stopped = parse_u64(stat, "numStopped");
    out.active_tasks = static_cast<std::size_t>(active);
    out.waiting_tasks = static_cast<std::size_t>(waiting);
    out.stopped_tasks = static_cast<std::size_t>(stopped);
    return out;
}

nlohmann::json connection_rows_to_json(
    const std::vector<falcon::ConnectionRow>& rows) {
    nlohmann::json out = nlohmann::json::array();
    for (const auto& row : rows) {
        out.push_back(nlohmann::json{
            {"endpoint", row.endpoint},
            {"client", row.client},
            {"source", row.source},
            {"status", row.status},
            {"downSpeed", std::to_string(row.down_speed)},
            {"upSpeed", std::to_string(row.up_speed)},
            {"downloaded", std::to_string(row.downloaded)},
            {"uploaded", std::to_string(row.uploaded)},
            {"progress", row.progress},
        });
    }
    return out;
}

std::vector<falcon::ConnectionRow> connection_rows_from_json(
    const nlohmann::json& value) {
    std::vector<falcon::ConnectionRow> out;
    if (!value.is_array()) return out;
    for (const auto& item : value) {
        if (!item.is_object()) continue;
        falcon::ConnectionRow row;
        auto text = [&item](const char* key) {
            const auto it = item.find(key);
            return (it != item.end() && it->is_string())
                       ? it->get<std::string>() : std::string();
        };
        row.endpoint = text("endpoint");
        row.client = text("client");
        row.source = text("source");
        row.status = text("status");
        row.down_speed = parse_u64(item, "downSpeed");
        row.up_speed = parse_u64(item, "upSpeed");
        row.downloaded = parse_u64(item, "downloaded");
        row.uploaded = parse_u64(item, "uploaded");
        const auto progress = item.find("progress");
        if (progress != item.end() && progress->is_number()) {
            row.progress = progress->get<double>();
        }
        if (!row.endpoint.empty()) out.push_back(std::move(row));
    }
    return out;
}

} // namespace falcon::daemon::rpc
