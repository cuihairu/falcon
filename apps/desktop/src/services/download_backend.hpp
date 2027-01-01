/**
 * @file download_backend.hpp
 * @brief 下载后端抽象：进程内引擎 / daemon RPC 两种实现
 * @author Falcon Team
 * @date 2026-09-11
 */

#pragma once

#include <rpc/rpc_snapshots.hpp>
#include <rpc/json_rpc_client.hpp>

#include <falcon/task_files/trash_store.hpp>

#include <falcon/download_options.hpp>
#include <falcon/types.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace falcon::desktop {

/// 新建任务的结果（同步返回；任务本身随后经快照轮询进入 UI）
struct AddTaskResult {
    bool ok = false;
    TaskId id = 0;
    std::string error;
    // A lost RPC response is not proof that a create operation failed.
    bool outcome_unknown = false;
};

/// 下载后端接口。所有方法在 DownloadService 的 worker 线程调用，
/// 实现无需额外的线程安全保证；查询方法允许阻塞（RPC 为网络往返）。
class IDownloadBackend {
public:
    virtual ~IDownloadBackend() = default;

    // ---- 任务控制 ----
    virtual AddTaskResult add_task(const std::string& url,
                                   const falcon::DownloadOptions& options,
                                   bool start_immediately) = 0;
    virtual bool pause_task(falcon::TaskId id) = 0;
    virtual bool resume_task(falcon::TaskId id) = 0;
    /// 取消活动/暂停中的任务（回收到终态，使 remove_task 可以移除）。
    /// 两种标准后端都支持取消。取消后任务保留在历史中，再次移除删除记录。
    virtual bool cancel_task(falcon::TaskId id) {
        (void)id;
        return false;
    }
    virtual bool remove_task(falcon::TaskId id) = 0;
    /// 返回清除的任务数
    virtual std::size_t remove_finished_tasks() = 0;
    virtual bool set_priority(falcon::TaskId id, falcon::TaskPriority priority) = 0;

    // ---- 全局设置 ----
    virtual void apply_global_settings(std::size_t max_concurrent_tasks,
                                       std::size_t global_speed_limit_bytes,
                                       std::size_t global_upload_speed_limit_bytes) = 0;
    /// 做种全局默认值（IPC/扩展等无对话框路径的新任务按此填充；
    /// 对话框路径总是显式携带两字段，不受影响）。负 ratio 视为未设。
    virtual void apply_seed_defaults(double seed_ratio,
                                     std::size_t seed_time_minutes) {
        (void)seed_ratio;
        (void)seed_time_minutes;
    }

    // ---- 查询 ----
    /// 全量任务快照（active + waiting + stopped）；后端不可达时返回空列表
    virtual std::vector<falcon::daemon::rpc::TaskSnapshot> fetch_tasks() = 0;
    /// 全局统计；不可用时返回 nullopt
    virtual std::optional<falcon::daemon::rpc::GlobalStats> fetch_stats() = 0;

    // ---- 做种控制（BitTorrent） ----
    /// 请求任务停止做种。仅在做种中的任务上成功；任务不存在或未在做种
    /// 返回 false。
    virtual bool stop_seeding(falcon::TaskId id) {
        (void)id;
        return false;
    }

    // ---- 成品文件管理 ----
    /// On remote backends, remove the file and task at the execution node.
    virtual std::string purge_remote_task(falcon::TaskId) {
        return "Permanent deletion is not supported by this backend";
    }

    /// 重命名已完成任务的成品文件（todo UI-DL-006）：new_filename 仅文件名
    /// （不含路径分隔符），在同目录内改名；磁盘改名与任务记录路径同步更新，
    /// 重启保持。返回空串成功，非空为失败原因。
    virtual std::string rename_task(falcon::TaskId id,
                                    const std::string& new_filename) {
        (void)id;
        (void)new_filename;
        return "rename is not supported by this backend";
    }

    /// 移动已完成任务的成品文件到目标目录（todo UI-DL-009）：跨卷走
    /// copy+删除回退；磁盘移动与任务记录路径同步更新，重启保持。目标目录
    /// 不存在时创建（含中间目录）；绝不覆盖既有文件。返回空串成功，非空
    /// 为失败原因（失败时源文件原地完好，可继续打开）。
    virtual std::string move_task(falcon::TaskId id,
                                  const std::string& target_dir) {
        (void)id;
        (void)target_dir;
        return "move is not supported by this backend";
    }

    /// In-process adapters borrow the service-owned trash store until stop.
    /// Remote adapters keep all mutations on the daemon host.
    virtual void set_local_trash_store(falcon::TrashStore*) {}
    virtual bool trash_available() { return false; }
    /// 软删除：daemon 侧取消（如活动）+ 移除任务 + 成品移入回收站 +
    /// 记录删除。false = 失败（任务仍在列表，可重试）。
    virtual bool trash_task(falcon::TaskId id) {
        (void)id;
        return false;
    }
    virtual std::string trash_task_error(falcon::TaskId id) {
        return trash_task(id) ? std::string{} : "Failed to move task to trash";
    }
    virtual std::vector<TrashEntry> trash_list() { return {}; }
    /// 恢复：返回恢复后的实际路径；条目不存在返回 nullopt
    virtual std::optional<std::string> trash_restore(falcon::TaskId id) {
        (void)id;
        return std::nullopt;
    }
    /// 彻底删除：回收站文件 + 条目一并清除；条目不存在返回 false
    virtual bool trash_purge(falcon::TaskId id) {
        (void)id;
        return false;
    }
    /// 清空全部条目与文件，返回清除条数
    virtual int trash_clear() { return 0; }

    // ---- 事件驱动（可选能力） ----
    /// 注册"有新事件"唤醒回调：daemon 推送通知（任务状态变更/进度更新）时
    /// 触发，调用方据此立即刷新快照，把轮询降为兜底路径。
    /// 回调从后端内部线程调用，须线程安全且不得阻塞；
    /// 传空 std::function 解除注册（返回后保证不再有在途调用）。
    /// 默认实现为无操作（无事件源的后端）。
    virtual void set_wake_callback(std::function<void()> callback) {
        (void)callback;
    }
};

/// 进程内引擎后端：直接持有 DownloadEngine（原 desktop 行为）
std::unique_ptr<IDownloadBackend> make_inprocess_backend();

/// daemon RPC 后端：经 Falcon JSON-RPC 访问 falcon-daemon
std::unique_ptr<IDownloadBackend> make_daemon_rpc_backend(
    falcon::daemon::rpc::JsonRpcClientConfig config);

} // namespace falcon::desktop
