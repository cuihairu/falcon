/**
 * @file download_backend.cpp
 * @brief IDownloadBackend 两个实现：进程内引擎 / daemon RPC
 * @author Falcon Team
 * @date 2026-09-11
 */

#include "download_backend.hpp"
#include "task_snapshot_cache.hpp"

#include <rpc/websocket_rpc_client.hpp>

#include <falcon/download_engine.hpp>
#include <falcon/task_control_service.hpp>
#include <falcon/download.hpp>
#include <falcon/task_files/task_file_service.hpp>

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

class InProcessBackend final : public IDownloadBackend {
public:
    InProcessBackend()
        : engine_(falcon::create_download_engine()),
          task_controls_(*engine_), files_(*engine_) {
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
        falcon::DownloadTask::Ptr task;
        try {
            task = engine_->add_task(
                url, with_seed_defaults(options, seed_ratio_default_, seed_time_default_));
        } catch (const std::exception& e) {
            result.error = e.what();
            return result;
        }
        if (!task) {
            result.error = "URL is not supported";
            return result;
        }
        result.id = task->id();
        if (start_immediately) {
            if (!engine_->start_task(result.id)) {
                result.outcome_unknown = !engine_->discard_unstarted_task(result.id);
                result.error = "Could not start download task";
                return result;
            }
        } else {
            engine_->pause_task(result.id);
        }
        result.ok = true;
        return result;
    }

    bool pause_task(falcon::TaskId id) override {
        return task_controls_.execute(id, falcon::TaskCommandKind::Pause) ==
               falcon::TaskControlResult::Applied;
    }
    bool resume_task(falcon::TaskId id) override {
        return task_controls_.execute(id, falcon::TaskCommandKind::Resume) ==
               falcon::TaskControlResult::Applied;
    }
    // 引擎 remove_task 只收终态任务——删除暂停/下载中任务前先 cancel
    // （顺带修复"删除暂停任务静默失败"：TaskManager 的 is_finished
    // 不含 Paused，此前 remove 对 Paused 任务恒返回 false）。
    bool cancel_task(falcon::TaskId id) override {
        return task_controls_.execute(id, falcon::TaskCommandKind::Cancel) ==
               falcon::TaskControlResult::Applied;
    }
    bool remove_task(falcon::TaskId id) override {
        const auto task = engine_->get_task(id);
        if (!task) return false;
        if (!task->is_finished()) return cancel_task(id);
        return !files_.remove_history(id);
    }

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

    std::string rename_task(falcon::TaskId id, const std::string& filename) override {
        auto error = files_.relocate(id, filename, false);
        return error ? error->message : std::string{};
    }
    std::string move_task(falcon::TaskId id, const std::string& directory) override {
        auto error = files_.relocate(id, directory, true);
        return error ? error->message : std::string{};
    }
    void set_local_trash_store(TrashStore* store) override { files_.set_trash_store(store); }
    bool trash_available() override { return files_.has_trash(); }
    bool trash_task(falcon::TaskId id) override { return trash_task_error(id).empty(); }
    std::string trash_task_error(falcon::TaskId id) override {
        const auto error = files_.dispose(id, false);
        return error ? error->message : std::string{};
    }
    std::string purge_remote_task(falcon::TaskId id) override {
        const auto error = files_.dispose(id, true);
        return error ? error->message : std::string{};
    }
    std::vector<TrashEntry> trash_list() override { return files_.list_trash(); }
    std::optional<std::string> trash_restore(falcon::TaskId id) override {
        return files_.restore_trash(id);
    }
    bool trash_purge(falcon::TaskId id) override { return files_.purge_trash(id); }
    int trash_clear() override { return files_.clear_trash(); }

    std::vector<falcon::daemon::rpc::TaskSnapshot> fetch_tasks() override {
        std::vector<falcon::daemon::rpc::TaskSnapshot> out;
        out.reserve(engine_->get_total_task_count());
        for (const auto& task : engine_->get_all_tasks()) {
            if (task) {
                out.push_back(falcon::daemon::rpc::snapshot_from_core_task(
                    task->snapshot(engine_->node_id())));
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
    falcon::TaskControlService task_controls_;
    falcon::TaskFileService files_;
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

/// DownloadOptions → falcon.task.create 选项。只填非空项，空字符串值会被
/// RPC 拒绝。
nlohmann::json options_to_rpc(const falcon::DownloadOptions& options) {
    nlohmann::json out = nlohmann::json::object();
    if (!options.output_directory.empty()) {
        out["dir"] = options.output_directory;
    }
    if (!options.output_filename.empty()) {
        out["out"] = options.output_filename;
    }
    if (options.max_connections > 0) {
        // 当前客户端的 max-connection-per-server 上限为 16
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
    // 做种策略（Falcon daemon 扩展键）
    {
        std::ostringstream ratio_stream;
        ratio_stream << options.seed_ratio;
        out["seed-ratio"] = ratio_stream.str();
    }
    // UI-DL-008 重新下载依赖该键：daemon 侧 DownloadOptions 默认 false，
    // 缺省显式写 false 与键缺席同语义（原样透传，无行为变化）
    out["auto-file-renaming"] = options.auto_file_renaming ? "true" : "false";
    out["seed-time"] = std::to_string(options.seed_time_minutes);
    out["pull-multi-source"] = options.pull_multi_source ? "true" : "false";
    if (!options.expected_sha256.empty()) {
        out["expected-sha256"] = options.expected_sha256;
    }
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
        // 事件流驱动：daemon 的全部通知（falcon.task.started/Pause/Complete/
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
        falcon::daemon::rpc::JsonRpcError err;
        const auto filled = with_seed_defaults(options, seed_ratio_default_,
                                               seed_time_default_);
        auto rpc_options = options_to_rpc(filled);
        if (!start_immediately) {
            // Older daemons ignore unknown options and would start immediately.
            const auto version = client_.call("falcon.daemon.version",
                                              nlohmann::json::array(), &err);
            if (!version || !version->contains("enabledFeatures") ||
                !(*version)["enabledFeatures"].is_array() ||
                std::none_of((*version)["enabledFeatures"].begin(),
                             (*version)["enabledFeatures"].end(),
                             [](const auto& f) { return f == "deferred-start"; })) {
                result.error = err.message.empty()
                    ? "Daemon does not support deferred start" : err.message;
                return result;
            }
            rpc_options["start-immediately"] = "false";
        }
        auto gid = client_.add_uri({url}, rpc_options, &err);
        if (!gid) {
            result.error = err.message.empty() ? "addUri failed" : err.message;
            result.outcome_unknown = err.code == 0 || err.code == -32000
                                     || err.code == -32700 || err.code == -32600;
            return result;
        }
        auto id = falcon::daemon::rpc::task_id_from_gid(*gid);
        if (!id) {
            result.error = "daemon returned invalid gid: " + *gid;
            result.outcome_unknown = true;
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

    bool cancel_task(falcon::TaskId id) override {
        falcon::daemon::rpc::JsonRpcError err;
        return static_cast<bool>(client_.remove(gid_for(id), &err));
    }

    bool remove_task(falcon::TaskId id) override {
        falcon::daemon::rpc::JsonRpcError err;
        const auto gid = gid_for(id);
        const auto task = client_.call("falcon.task.get", nlohmann::json::array({gid}), &err);
        if (!task || !task->is_object()) return false;
        const auto state = task->value("status", "");
        if (state == "complete" || state == "error" || state == "removed")
            return client_.remove_download_result(gid, &err);
        return cancel_task(id);
    }

    std::size_t remove_finished_tasks() override {
        // RPC 不返回清除数量；快照刷新后列表自然收敛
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

    bool trash_task(falcon::TaskId id) override { return trash_task_error(id).empty(); }
    std::string trash_task_error(falcon::TaskId id) override {
        falcon::daemon::rpc::JsonRpcError err;
        if (client_.call("falcon.trashTask", nlohmann::json::array({gid_for(id)}), &err))
            return {};
        return err.message.empty() ? "Failed to move task to trash" : err.message;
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
        return cache_.refresh([this](const auto& method, auto params, auto* error) {
            return client_.call(method, std::move(params), error);
        });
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
    TaskSnapshotCache cache_;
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
