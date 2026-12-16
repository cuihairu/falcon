/**
 * @file download_backend.cpp
 * @brief IDownloadBackend 两个实现：进程内引擎 / daemon RPC
 * @author Falcon Team
 * @date 2026-09-11
 */

#include "download_backend.hpp"

#include <rpc/websocket_rpc_client.hpp>

#include <falcon/download_engine.hpp>
#include <falcon/protocols/builtin_handlers.hpp>
#include <falcon/protocols/fs_rename.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>

namespace falcon::desktop {

namespace {

// ============================================================================
// DownloadTask → TaskSnapshot（进程内后端专用；RPC 后端走 aria2 JSON 转换）
// ============================================================================

falcon::daemon::rpc::TaskSnapshot snapshot_from_download_task(
    const falcon::DownloadTask& task) {
    falcon::daemon::rpc::TaskSnapshot snap;
    snap.id = task.id();
    snap.url = task.url();
    snap.output_path = task.output_path();
    snap.status = task.status();
    snap.progress = static_cast<double>(task.progress());
    snap.total_bytes = task.total_bytes();
    snap.downloaded_bytes = task.downloaded_bytes();
    snap.speed = static_cast<std::uint64_t>(task.speed());
    snap.error_message = task.error_message();
    snap.priority = task.get_priority();
    const auto seed = task.get_seed_info();
    snap.seed_uploaded_bytes = seed.uploaded_bytes;
    snap.upload_speed = seed.upload_speed;
    snap.upload_active = seed.upload_active;
    snap.seed_downloaded_bytes = seed.downloaded_bytes;
    snap.seed_total_size = seed.total_size;
    snap.seeded_seconds = seed.seeded_seconds;
    snap.seeding_active = seed.seeding_active;
    snap.seed_stop_reason = seed.stop_reason;
    // 协议层节点计数（todo UI-DL-004）：多源协议有值，单源 unset
    // （与 0 区分——0 是真实计数）
    const auto peers = task.get_peer_counts();
    snap.num_seeders = peers.seeders;
    snap.num_connections = peers.connections;
    // 来源细分计数（todo UI-FIND-002）：协议层可枚举来源时发布
    snap.num_dht = peers.dht;
    snap.num_tracker = peers.tracker;
    snap.num_pex = peers.pex;
    // 文件校验结果（todo UI-DL-005）：元数据协议（Metalink）发布，
    // 无校验源协议 unset
    if (const auto v = task.get_verification()) {
        falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot snap_v;
        snap_v.algorithm = v->algorithm;
        snap_v.expected = v->expected_hash;
        snap_v.calculated = v->calculated_hash;
        switch (v->status) {
            case falcon::VerificationStatus::InProgress:
                snap_v.status = falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot::Status::InProgress;
                break;
            case falcon::VerificationStatus::Passed:
                snap_v.status = falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot::Status::Passed;
                break;
            case falcon::VerificationStatus::Failed:
                snap_v.status = falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot::Status::Failed;
                break;
        }
        snap.verification = std::move(snap_v);
    }
    // Falcon 扩展字段：完成时刻（todo UI-DL-002；未完成 = unset）
    if (const auto epoch = task.completed_at_epoch(); epoch > 0) {
        snap.completed_at = static_cast<std::uint64_t>(epoch);
    }
    return snap;
}

// ============================================================================
// 做种默认值填充（两后端共用）
// ============================================================================

/// seed_ratio < 0 是桌面层约定的"未显式设置"哨兵（IPC/扩展/发现页等
/// 无对话框路径），按全局做种默认填充；对话框路径 >= 0 已显式携带
/// 两字段，原样透传。
falcon::DownloadOptions with_seed_defaults(const falcon::DownloadOptions& options,
                                           double ratio,
                                           std::size_t minutes) {
    auto out = options;
    if (out.seed_ratio < 0) {
        out.seed_ratio = ratio;
        out.seed_time_minutes = minutes;
    }
    return out;
}

// ============================================================================
// 成品重命名（todo UI-DL-006，进程内后端用）
// ============================================================================

/// 校验新文件名并拼出同目录目标路径：非空、不含路径分隔符、不与目标同名、
/// 目标不存在（绝不覆盖既有文件）。非法/已存在返回空 path。
std::filesystem::path rename_target_path(const std::string& current_path,
                                         const std::string& new_filename) {
    if (new_filename.empty() ||
        new_filename.find('/') != std::string::npos ||
        new_filename.find('\\') != std::string::npos) {
        return {};
    }
    const std::filesystem::path current(current_path);
    const std::filesystem::path target = current.parent_path() / new_filename;
    if (target == current || std::filesystem::exists(std::filesystem::symlink_status(target))) {
        return {};
    }
    return target;
}

// ============================================================================
// 成品移动（todo UI-DL-009，进程内后端用）
// ============================================================================

/// 校验移动目标：源文件在、目标目录可拼出、目标文件不存在（绝不覆盖）。
/// 非法/已存在返回空 path；成功时已创建目标目录（含中间目录）。
std::filesystem::path move_target_path(const std::string& current_path,
                                       const std::string& target_dir) {
    if (target_dir.empty()) {
        return {};
    }
    const std::filesystem::path current(current_path);
    std::error_code exists_ec;
    if (!std::filesystem::is_regular_file(current, exists_ec) || exists_ec) {
        return {};
    }
    const std::filesystem::path target =
        std::filesystem::path(target_dir) / current.filename();
    if (std::filesystem::exists(std::filesystem::symlink_status(target))) {
        return {};
    }
    std::error_code mkdir_ec;
    std::filesystem::create_directories(target.parent_path(), mkdir_ec);
    if (mkdir_ec) {
        return {};
    }
    return target;
}

// ============================================================================
// InProcessBackend
// ============================================================================

class InProcessBackend final : public IDownloadBackend {
public:
    InProcessBackend() : engine_(std::make_unique<falcon::DownloadEngine>()) {
        engine_->register_builtin_handlers(falcon::register_builtin_protocol_handlers);
        // TaskManager 后台清理默认每 60s 擦除终态任务（daemon 有 SQLite
        // 落库不受影响），桌面进程内后端直接读引擎内存——不关掉的话
        // 下载完成的任务一分钟后就从列表里蒸发。设为极大值等效禁用，
        // 终态任务保留至用户"清除已完成"显式清理。
        engine_->set_cleanup_interval(std::chrono::hours(24 * 365));
    }

    AddTaskResult add_task(const std::string& url,
                           const falcon::DownloadOptions& options,
                           bool start_immediately) override {
        AddTaskResult result;
        auto task = engine_->add_task(
            url, with_seed_defaults(options, seed_ratio_default_, seed_time_default_));
        if (!task) {
            result.error = "URL is not supported";
            return result;
        }
        result.id = task->id();
        if (start_immediately) {
            (void)engine_->start_task(result.id);
        }
        result.ok = true;
        return result;
    }

    bool pause_task(falcon::TaskId id) override { return engine_->pause_task(id); }
    bool resume_task(falcon::TaskId id) override { return engine_->resume_task(id); }
    // 引擎 remove_task 只收终态任务——删除暂停/下载中任务前先 cancel
    // （顺带修复"删除暂停任务静默失败"：TaskManager 的 is_finished
    // 不含 Paused，此前 remove 对 Paused 任务恒返回 false）。
    bool cancel_task(falcon::TaskId id) override { return engine_->cancel_task(id); }
    bool remove_task(falcon::TaskId id) override { return engine_->remove_task(id); }

    std::size_t remove_finished_tasks() override {
        return engine_->remove_finished_tasks();
    }

    bool set_priority(falcon::TaskId id, falcon::TaskPriority priority) override {
        return engine_->adjust_task_priority(id, priority);
    }

    void apply_global_settings(std::size_t max_concurrent_tasks,
                               std::size_t global_speed_limit_bytes,
                               std::size_t global_upload_speed_limit_bytes) override {
        engine_->set_max_concurrent_tasks(max_concurrent_tasks);
        engine_->set_global_speed_limit(global_speed_limit_bytes);
        engine_->set_global_upload_speed_limit(global_upload_speed_limit_bytes);
    }

    void apply_seed_defaults(double seed_ratio,
                             std::size_t seed_time_minutes) override {
        seed_ratio_default_ = seed_ratio;
        seed_time_default_ = seed_time_minutes;
    }

    bool stop_seeding(falcon::TaskId id) override {
        const auto task = engine_->get_task(id);
        if (!task || !task->get_seed_info().seeding_active) {
            return false;
        }
        task->request_stop_seeding();
        return true;
    }

    std::string rename_task(falcon::TaskId id,
                            const std::string& new_filename) override {
        const auto task = engine_->get_task(id);
        if (!task || task->status() != falcon::TaskStatus::Completed) {
            return "task not found or not completed";
        }
        // 进程内后端：磁盘改名 + 引擎内存路径同步（发布改名重试 helper，
        // Windows sharing violation 是 transient——见 fs_rename.hpp）
        const auto current = task->output_path();
        const auto target = rename_target_path(current, new_filename);
        if (target.empty()) {
            return "invalid filename or target already exists";
        }
        const auto result = falcon::protocols::detail::rename_with_retry(
            std::filesystem::path(current), target);
        if (!result.ok) {
            return result.error;
        }
        task->set_output_path(target.string());
        return {};
    }

    std::string move_task(falcon::TaskId id,
                          const std::string& target_dir) override {
        const auto task = engine_->get_task(id);
        if (!task || task->status() != falcon::TaskStatus::Completed) {
            return "task not found or not completed";
        }
        // 进程内后端：磁盘移动（rename 优先，跨卷 copy+删除 回退）+ 引擎
        // 内存路径同步——见 fs_rename.hpp；失败时源文件原地完好
        const auto current = task->output_path();
        const auto target = move_target_path(current, target_dir);
        if (target.empty()) {
            return "invalid target directory or target already exists";
        }
        const auto result = falcon::protocols::detail::move_with_fallback(
            std::filesystem::path(current), target);
        if (!result.ok) {
            return result.error;
        }
        task->set_output_path(target.string());
        return {};
    }

    std::vector<falcon::daemon::rpc::TaskSnapshot> fetch_tasks() override {
        std::vector<falcon::daemon::rpc::TaskSnapshot> out;
        out.reserve(engine_->get_total_task_count());
        for (const auto& task : engine_->get_all_tasks()) {
            if (task) {
                out.push_back(snapshot_from_download_task(*task));
            }
        }
        return out;
    }

    std::optional<falcon::daemon::rpc::GlobalStats> fetch_stats() override {
        falcon::daemon::rpc::GlobalStats stats;
        stats.download_speed = static_cast<std::uint64_t>(engine_->get_total_speed());
        std::size_t waiting = 0;
        std::size_t stopped = 0;
        for (const auto& task : engine_->get_all_tasks()) {
            if (!task) {
                continue;
            }
            switch (task->status()) {
                case falcon::TaskStatus::Pending:
                    ++waiting;
                    break;
                case falcon::TaskStatus::Completed:
                case falcon::TaskStatus::Failed:
                case falcon::TaskStatus::Cancelled:
                    ++stopped;
                    break;
                default:
                    break;  // Downloading/Preparing 计入 active
            }
        }
        stats.active_tasks = engine_->get_active_task_count();
        stats.waiting_tasks = waiting;
        stats.stopped_tasks = stopped;
        return stats;
    }

private:
    std::unique_ptr<falcon::DownloadEngine> engine_;
    double seed_ratio_default_ = 1.0;
    std::size_t seed_time_default_ = 0;
};

// ============================================================================
// DaemonRpcBackend
// ============================================================================

std::string gid_for(falcon::TaskId id) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(id));
    return buf;
}

/// falcon.trashList 条目 JSON → TrashEntry（键形状由 daemon dispatch 写出）
TrashEntry trash_entry_from_json(const nlohmann::json& j) {
    TrashEntry e;
    e.id = j.value("id", std::uint64_t{0});
    e.url = j.value("url", std::string{});
    e.output_path = j.value("outputPath", std::string{});
    e.file_name = j.value("fileName", std::string{});
    e.total_bytes = j.value("totalBytes", std::uint64_t{0});
    e.status = j.value("status", std::string{});
    e.file_in_trash = j.value("fileInTrash", false);
    e.trash_file_path = j.value("trashFilePath", std::string{});
    e.deleted_at = j.value("deletedAt", std::int64_t{0});
    return e;
}

/// DownloadOptions → aria2 addUri options。只填非空项，空字符串值会被
/// aria2 语义拒绝。
nlohmann::json options_to_aria2(const falcon::DownloadOptions& options) {
    nlohmann::json out = nlohmann::json::object();
    if (!options.output_directory.empty()) {
        out["dir"] = options.output_directory;
    }
    if (!options.output_filename.empty()) {
        out["out"] = options.output_filename;
    }
    if (options.max_connections > 0) {
        // aria2 的 max-connection-per-server 上限为 16
        const auto capped = std::min<std::size_t>(options.max_connections, 16);
        out["max-connection-per-server"] = std::to_string(capped);
        out["split"] = std::to_string(capped);
    }
    if (!options.user_agent.empty()) {
        out["user-agent"] = options.user_agent;
    }
    if (!options.referer.empty()) {
        out["referer"] = options.referer;
    }
    out["max-download-limit"] =
        options.speed_limit > 0 ? std::to_string(options.speed_limit) : "0";
    // 做种策略（Falcon daemon 扩展键；aria2 严格客户端/服务器忽略未知键）
    {
        std::ostringstream ratio_stream;
        ratio_stream << options.seed_ratio;
        out["seed-ratio"] = ratio_stream.str();
    }
    // UI-DL-008 重新下载依赖该键：daemon 侧 DownloadOptions 默认 false，
    // 缺省显式写 false 与键缺席同语义（原样透传，无行为变化）
    out["auto-file-renaming"] = options.auto_file_renaming ? "true" : "false";
    out["seed-time"] = std::to_string(options.seed_time_minutes);
    const auto cookie = options.headers.find("Cookie");
    if (cookie != options.headers.end() && !cookie->second.empty()) {
        out["header"] = nlohmann::json::array({"Cookie: " + cookie->second});
    }
    return out;
}

class DaemonRpcBackend final : public IDownloadBackend {
public:
    explicit DaemonRpcBackend(falcon::daemon::rpc::JsonRpcClientConfig config)
        : client_(std::move(config)) {
        // 事件流驱动：daemon 的全部通知（aria2.onDownloadStart/Pause/Complete/
        // Error/Stop + falcon.onProgress）都意味着快照有变化，唤醒调用方刷新。
        // 与 set_wake_callback 互斥（client 侧保证），析构时序安全。
        client_.set_notification_handler(
            [this](const std::string& method, const std::string& params_json) {
                (void)method;
                (void)params_json;
                std::lock_guard<std::mutex> lock(dispatch_mutex_);
                if (wake_callback_) wake_callback_();
            });
    }

    /// set_wake_callback 与通知分发互斥：返回后读线程不会再进入旧回调，
    /// DownloadService 可据此安全地先行析构其成员
    void set_wake_callback(std::function<void()> callback) override {
        std::lock_guard<std::mutex> lock(dispatch_mutex_);
        wake_callback_ = std::move(callback);
    }

    ~DaemonRpcBackend() override {
        // 成员按声明逆序析构会先销毁 wake_callback_ 再析构 client_——
        // 若读线程此时正在分发通知会调用已析构的回调。先断开连接
        // （join 读线程）保证分发静止。
        client_.disconnect();
    }

    AddTaskResult add_task(const std::string& url,
                           const falcon::DownloadOptions& options,
                           bool start_immediately) override {
        AddTaskResult result;
        (void)start_immediately;  // aria2.addUri 默认即启动（除非 forcePause 选项）
        falcon::daemon::rpc::JsonRpcError err;
        const auto filled = with_seed_defaults(options, seed_ratio_default_,
                                               seed_time_default_);
        auto gid = client_.add_uri({url}, options_to_aria2(filled), &err);
        if (!gid) {
            result.error = err.message.empty() ? "addUri failed" : err.message;
            return result;
        }
        auto id = falcon::daemon::rpc::task_id_from_gid(*gid);
        if (!id) {
            result.error = "daemon returned invalid gid: " + *gid;
            return result;
        }
        result.ok = true;
        result.id = *id;
        return result;
    }

    bool pause_task(falcon::TaskId id) override {
        falcon::daemon::rpc::JsonRpcError err;
        return static_cast<bool>(client_.pause(gid_for(id), &err));
    }

    bool resume_task(falcon::TaskId id) override {
        falcon::daemon::rpc::JsonRpcError err;
        return static_cast<bool>(client_.unpause(gid_for(id), &err));
    }

    bool remove_task(falcon::TaskId id) override {
        falcon::daemon::rpc::JsonRpcError err;
        return static_cast<bool>(client_.remove(gid_for(id), &err));
    }

    std::size_t remove_finished_tasks() override {
        // aria2 不返回清除数量；快照刷新后列表自然收敛
        (void)client_.purge_download_result();
        return 0;
    }

    bool set_priority(falcon::TaskId id, falcon::TaskPriority priority) override {
        falcon::daemon::rpc::JsonRpcError err;
        return static_cast<bool>(client_.change_priority(
            gid_for(id), static_cast<int>(priority), &err));
    }

    void apply_global_settings(std::size_t max_concurrent_tasks,
                               std::size_t global_speed_limit_bytes,
                               std::size_t global_upload_speed_limit_bytes) override {
        nlohmann::json options = nlohmann::json::object();
        options["max-concurrent-downloads"] = std::to_string(max_concurrent_tasks);
        options["max-overall-download-limit"] =
            global_speed_limit_bytes > 0 ? std::to_string(global_speed_limit_bytes) : "0";
        options["max-overall-upload-limit"] =
            global_upload_speed_limit_bytes > 0
                ? std::to_string(global_upload_speed_limit_bytes) : "0";
        (void)client_.change_global_option(options);
    }

    void apply_seed_defaults(double seed_ratio,
                             std::size_t seed_time_minutes) override {
        seed_ratio_default_ = seed_ratio;
        seed_time_default_ = seed_time_minutes;
    }

    bool stop_seeding(falcon::TaskId id) override {
        falcon::daemon::rpc::JsonRpcError err;
        return static_cast<bool>(client_.call("falcon.stopSeeding",
                                              nlohmann::json::array({gid_for(id)}),
                                              &err));
    }

    std::string rename_task(falcon::TaskId id,
                            const std::string& new_filename) override {
        // daemon 所在机器执行磁盘改名并更新 storage 记录（todo UI-DL-006）
        falcon::daemon::rpc::JsonRpcError err;
        const auto result = client_.call("falcon.renameTask",
                                         nlohmann::json::array({gid_for(id),
                                                                new_filename}),
                                         &err);
        if (!result) {
            return err.message.empty() ? "renameTask failed" : err.message;
        }
        return {};
    }

    std::string move_task(falcon::TaskId id,
                          const std::string& target_dir) override {
        // daemon 所在机器执行磁盘移动并更新 storage 记录（todo UI-DL-009）
        falcon::daemon::rpc::JsonRpcError err;
        const auto result = client_.call("falcon.moveTask",
                                         nlohmann::json::array({gid_for(id),
                                                                target_dir}),
                                         &err);
        if (!result) {
            return err.message.empty() ? "moveTask failed" : err.message;
        }
        return {};
    }

    // ---- 回收站（todo UI-DL-011）：falcon.trash* 族 Falcon 扩展方法，
    // 条目与暂存文件都在 daemon 所在机器
    bool trash_available() override { return true; }

    std::string purge_remote_task(falcon::TaskId id) override {
        falcon::daemon::rpc::JsonRpcError err;
        if (!client_.call("falcon.purgeTask", nlohmann::json::array({gid_for(id)}), &err)) {
            return err.message.empty() ? "Permanent deletion failed" : err.message;
        }
        return {};
    }

    bool trash_task(falcon::TaskId id) override {
        falcon::daemon::rpc::JsonRpcError err;
        return static_cast<bool>(client_.call("falcon.trashTask",
                                              nlohmann::json::array({gid_for(id)}),
                                              &err));
    }

    std::vector<TrashEntry> trash_list() override {
        std::vector<TrashEntry> out;
        falcon::daemon::rpc::JsonRpcError err;
        if (auto result = client_.call("falcon.trashList",
                                       nlohmann::json::array(), &err)) {
            if (result->is_array()) {
                for (const auto& item : *result) {
                    if (item.is_object()) {
                        out.push_back(trash_entry_from_json(item));
                    }
                }
            }
        }
        return out;
    }

    std::optional<std::string> trash_restore(falcon::TaskId id) override {
        falcon::daemon::rpc::JsonRpcError err;
        auto result = client_.call("falcon.trashRestore",
                                   nlohmann::json::array({gid_for(id)}), &err);
        if (!result || !result->is_string()) {
            return std::nullopt;
        }
        return result->get<std::string>();
    }

    bool trash_purge(falcon::TaskId id) override {
        falcon::daemon::rpc::JsonRpcError err;
        return static_cast<bool>(client_.call("falcon.trashPurge",
                                              nlohmann::json::array({gid_for(id)}),
                                              &err));
    }

    int trash_clear() override {
        falcon::daemon::rpc::JsonRpcError err;
        if (auto result = client_.call("falcon.trashClear",
                                       nlohmann::json::array(), &err)) {
            if (result->is_number_integer()) {
                return result->get<int>();
            }
        }
        return 0;
    }

    std::vector<falcon::daemon::rpc::TaskSnapshot> fetch_tasks() override {
        std::vector<falcon::daemon::rpc::TaskSnapshot> out;
        falcon::daemon::rpc::JsonRpcError err;

        if (auto active = client_.tell_active(&err)) {
            auto snaps = falcon::daemon::rpc::snapshots_from_status_array(*active);
            out.insert(out.end(), snaps.begin(), snaps.end());
        }
        if (auto waiting = client_.tell_waiting(&err)) {
            auto snaps = falcon::daemon::rpc::snapshots_from_status_array(*waiting);
            out.insert(out.end(), snaps.begin(), snaps.end());
        }
        if (auto stopped = client_.tell_stopped(&err)) {
            auto snaps = falcon::daemon::rpc::snapshots_from_status_array(*stopped);
            out.insert(out.end(), snaps.begin(), snaps.end());
        }
        return out;
    }

    std::optional<falcon::daemon::rpc::GlobalStats> fetch_stats() override {
        falcon::daemon::rpc::JsonRpcError err;
        auto stat = client_.get_global_stat(&err);
        if (!stat) {
            return std::nullopt;
        }
        return falcon::daemon::rpc::stats_from_global_stat_json(*stat);
    }

private:
    // WebSocket 单连接承载全部 RPC（请求/响应 + 通知）；断线下次 call 自动重连
    falcon::daemon::rpc::WebSocketRpcClient client_;
    std::mutex dispatch_mutex_;  // wake_callback_ 与通知分发互斥
    std::function<void()> wake_callback_;
    double seed_ratio_default_ = 1.0;
    std::size_t seed_time_default_ = 0;
};

} // namespace

std::unique_ptr<IDownloadBackend> make_inprocess_backend() {
    return std::make_unique<InProcessBackend>();
}

std::unique_ptr<IDownloadBackend> make_daemon_rpc_backend(
    falcon::daemon::rpc::JsonRpcClientConfig config) {
    return std::make_unique<DaemonRpcBackend>(std::move(config));
}

} // namespace falcon::desktop
