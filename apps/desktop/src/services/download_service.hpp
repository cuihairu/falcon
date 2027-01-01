/**
 * @file download_service.hpp
 * @brief 下载服务：worker 线程封装后端，经 Qt 信号向 GUI 线程推送快照
 * @author Falcon Team
 * @date 2026-09-11
 */

#pragma once

#include <services/download_backend.hpp>
#include <falcon/task_files/trash_store.hpp>

#include <QObject>
#include <QString>

#include <atomic>
#include <condition_variable>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

// 信号参数类型在 Qt6 下无需 Q_DECLARE_METATYPE：PMF connect 的跨线程
// 排队连接经 QMetaType::fromType 编译期解析（类型需可默认构造/可拷贝）。

namespace falcon::desktop {

/**
 * @brief 下载服务（QObject）
 *
 * 持有一个 IDownloadBackend，所有后端调用在内部 worker 线程执行
 * （RPC 实现会阻塞在网络往返上，不能占用 GUI 线程）。结果通过信号
 * 投递回 GUI 线程（跨线程自动 QueuedConnection）：
 * - tasks_refreshed/stats_refreshed：按轮询周期推送
 * - task_completed/task_failed：对比前后两轮快照得出（两种后端统一路径）
 *
 * 公开方法均为线程安全的命令提交，立即返回。
 */
class DownloadService : public QObject
{
    Q_OBJECT

public:
    /// trash_dir 非空时启用回收站（仅进程内后端传入；daemon 后端保持
    /// 旧行为：remove 即彻底删除）。目录为 <下载目录>/.falcon-trash。
    explicit DownloadService(std::unique_ptr<IDownloadBackend> backend,
                             std::string trash_dir,
                             QObject* parent = nullptr);
    ~DownloadService() override;

    DownloadService(const DownloadService&) = delete;
    DownloadService& operator=(const DownloadService&) = delete;

    /// 启动 worker 线程与轮询（重复调用无效果）。poll_interval_ms 为快照
    /// 轮询兜底周期；daemon RPC 后端注册事件回调后，通知到达会即时触发
    /// 额外刷新，实际延迟不受该周期约束。
    void start(int poll_interval_ms = 500);

    /// 停止 worker 线程（阻塞至线程退出；析构时自动调用）
    void stop();

    // ---- 命令（异步执行） ----
    /// Result is delivered through tracked_add_finished, never task_add_failed.
    [[nodiscard]] quint64 add_tracked_task(const QString& url,
                                           const falcon::DownloadOptions& options);
    void add_task(const QString& url, const falcon::DownloadOptions& options,
                  bool start_immediately);
    void pause_task(falcon::TaskId id);
    void resume_task(falcon::TaskId id);
    void remove_task(falcon::TaskId id);
    /// Permanently remove the task and its completed file at the execution node.
    void purge_task(falcon::TaskId id);
    void remove_finished_tasks();
    void set_priority(falcon::TaskId id, falcon::TaskPriority priority);
    void apply_global_settings(std::size_t max_concurrent_tasks,
                               std::size_t global_speed_limit_bytes,
                               std::size_t global_upload_speed_limit_bytes);
    /// 做种全局默认值（IPC/扩展路径新任务按此填充；负 ratio 视为未设）
    void apply_seed_defaults(double seed_ratio, std::size_t seed_time_minutes);
    /// 请求任务停止做种（BitTorrent；仅在做种中的任务上生效）
    void stop_seeding(falcon::TaskId id);
    /// 重命名已完成任务的成品文件（todo UI-DL-006）：仅文件名，同目录
    /// 改名；磁盘与任务记录路径同步更新。结果经 task_rename_finished
    /// 投递（GUI 线程）。
    void rename_task(falcon::TaskId id, const QString& new_filename);
    /// 移动已完成任务的成品文件到目标目录（todo UI-DL-009）：rename 优先
    /// 跨卷走 copy+删除回退；磁盘与任务记录路径同步更新，目标目录不存在
    /// 时创建。结果经 task_move_finished 投递（GUI 线程）。
    void move_task(falcon::TaskId id, const QString& target_dir);

    // ---- 回收站 ----
    /// 回收站是否可用：进程内后端 + trash_dir 非空（本地暂存区），或
    /// daemon 后端（falcon.trash* 族 RPC，暂存区在 daemon 所在机器，
    /// todo UI-DL-011）
    bool trash_available() const {
        return trash_store_ != nullptr || backend_->trash_available();
    }
    /// 删除任务进回收站：活动/暂停任务先取消再移除；Completed 任务的
    /// 成品文件移入回收站目录，其余只记录。
    void remove_task_to_trash(falcon::TaskId id);
    /// 回收站条目快照（store 内部互斥，GUI 线程可直读）
    std::vector<TrashEntry> trash_list() const;
    /// 恢复/彻底删除/清空（变更后发 trash_changed）
    void trash_restore(std::uint64_t id);
    void trash_purge(std::uint64_t id);
    void trash_clear();
    /// 自动清理保留天数（<=0 不自动清理；启动时的过期清理按此值执行）
    void set_trash_retention_days(int days) { trash_retention_days_.store(days); }

    /// 请求立即刷一轮快照（顶栏手动刷新）。线程安全；worker 忙碌时
    /// 只置位，由下一轮循环消化（天然合并）。
    void request_refresh();

signals:
    /// 每轮轮询推送全量任务快照（GUI 线程接收）
    void tasks_refreshed(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks);
    /// 每轮轮询推送全局统计（不可用时当轮不推送）
    void stats_refreshed(falcon::daemon::rpc::GlobalStats stats);
    /// 新建任务被后端拒绝
    void task_add_failed(const QString& url, const QString& reason);
    void tracked_add_finished(quint64 ticket, bool created, quint64 task_id,
                              const QString& reason, bool outcome_unknown);
    void task_purge_failed(const QString& reason);
    void trash_operation_failed(const QString& reason);
    /// 任务完成（从快照变化推断，进程内与 RPC 后端统一）
    void task_completed(falcon::TaskId id, const QString& output_path);
    /// 任务失败（从快照变化推断）
    void task_failed(falcon::TaskId id, const QString& error_message);
    /// 做种停止（达标自动停或手动停；从快照 seeding_active 翻转推断）。
    /// stop_reason："" 未知/旧版 daemon；"limit_reached" 达标自动停止；
    /// "manual" 用户手动停止
    void seeding_stopped(falcon::TaskId id, const QString& output_path,
                         const QString& stop_reason);
    /// 回收站内容变化（入站/恢复/彻底删除/清空/过期清理）；GUI 收到后
    /// 调 trash_list() 重新拉取并刷新回收站页
    void trash_changed();
    /// 成品重命名完成（todo UI-DL-006；reason 非空 = 失败原因）
    void task_rename_finished(falcon::TaskId id, bool ok, const QString& reason);
    /// 成品移动完成（todo UI-DL-009；reason 非空 = 失败原因）
    void task_move_finished(falcon::TaskId id, bool ok, const QString& reason);

private:
    void enqueue(std::function<void()>&& job);
    void notify_worker();
    /// 后端事件回调（daemon 通知到达）走 request_refresh()
    void worker_loop();
    /// 与上一轮快照对比，发出完成/失败事件
    void publish_transitions(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks);
    /// Smooth the displayed speed so brief empty sampling windows do not
    /// flash 0 B/s between real transfer samples. Worker thread only.
    void smooth_display_speeds(std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks);

    std::unique_ptr<IDownloadBackend> backend_;

    /// 回收站（trash_dir 非空才有实例）；变更类操作在 worker 线程执行
    std::unique_ptr<TrashStore> trash_store_;
    std::atomic<int> trash_retention_days_{7};
    std::atomic<quint64> next_ticket_{1};

    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> queue_;
    std::chrono::milliseconds poll_interval_{500};
    bool stop_flag_ = false;
    bool started_ = false;
    /// 后端事件到达标志（事件驱动刷新；轮询周期为兜底）
    bool refresh_requested_ = false;

    /// worker 线程私有：上一轮快照（按 id 索引）
    std::map<falcon::TaskId, falcon::daemon::rpc::TaskSnapshot> last_snapshot_;

    /// worker 线程私有：显示速度平滑状态
    struct SpeedSmoothing {
        std::uint64_t smoothed = 0;
        std::chrono::steady_clock::time_point last_nonzero{};
        std::chrono::steady_clock::time_point last_sample{};
    };
    std::map<falcon::TaskId, SpeedSmoothing> speed_smoothing_;
};

} // namespace falcon::desktop
