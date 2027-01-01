#include <falcon/protocol_registry.hpp>
#include <falcon/task_manager.hpp>
#include <falcon/event_dispatcher.hpp>
#include <falcon/protocol_handler.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/transfer_session.hpp>
#include <falcon/scheduler/scheduler.hpp>
#include "internal/thread_pool.hpp"
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <thread>
#include <tuple>
#include <utility>
#include <unordered_set>
#include <unordered_map>
#include <random>

#include "task_manager_persist_helpers.hpp"
#include "task_manager_event_bridge.hpp"
#include "task_manager_listener_registry.hpp"

namespace falcon {

/**
 * @brief 任务管理器实现类
 */
class TaskManager::Impl : public IEventListener {
public:
    Impl(const TaskManagerConfig& config, EventDispatcher* event_dispatcher)
        : config_(config)
        , node_id_(config.node_id.empty() ? generate_node_id() : config.node_id)
        , max_concurrent_tasks_(std::max<size_t>(1, config.max_concurrent_tasks))
        , flow_budget_(std::make_shared<DataFlowBudget>(
              std::max<std::size_t>(1, config.max_active_data_flows),
              std::max<std::size_t>(1, config.max_data_flows_per_task),
              std::max<std::size_t>(1, config.max_data_flows_per_host)))
        , write_budget_(std::make_shared<PendingWriteBudget>(
              std::max<std::size_t>(1, config.max_buffered_write_bytes),
              std::min(config.write_buffer_low_watermark,
                       std::max<std::size_t>(1, config.max_buffered_write_bytes) - 1)))
        , bandwidth_budget_(std::make_shared<BandwidthBudget>(0, 1024 * 1024))
        , running_(false)
        , event_bridge_(event_dispatcher, active_tasks_, active_mutex_,
                        [this](TaskId id) { return get_task(id); })
        , state_pool_(1) {}

    ~Impl() {
        stop();
        unbind_all_task_listeners();
    }

    /// 注入 this 作为任务 listener，并登记弱引用（职责委托给独立注册表）。
    void bind_task_listener(const DownloadTask::Ptr& task) {
        listener_registry_.attach(this, task);
    }

    /// 解绑所有任务的 listener 回调，避免宿主保留的 Ptr 触发悬垂调用。
    void unbind_all_task_listeners() {
        listener_registry_.detach_all();
    }

    void start() {
        if (running_) return;
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            scheduler_ = std::make_unique<scheduler::Scheduler>(max_concurrent_tasks_.load());
            running_ = true;
            std::vector<std::tuple<std::uint64_t, TaskId, TaskPriority>> pending;
            pending.reserve(queued_tasks_.size());
            for (const auto& [id, queued] : queued_tasks_) {
                pending.emplace_back(queued.sequence, id, queued.priority);
            }
            std::sort(pending.begin(), pending.end());
            for (const auto& [sequence, id, priority] : pending) {
                schedule_task_locked(id, sequence, priority);
            }
        }

        // 启动清理线程
        if (config_.cleanup_interval > std::chrono::seconds{0}) {
            cleanup_thread_ = std::thread([this] { cleanup_loop(); });
        }
    }

    void stop() {
        if (!running_) return;

        // Stop active downloads before joining scheduler workers.
        std::vector<DownloadTask::Ptr> to_cancel;
        {
            std::lock_guard<std::mutex> lock(tasks_mutex_);
            for (auto& [id, task] : tasks_) {
                if (task->is_active()) {
                    to_cancel.push_back(task);
                }
            }
        }
        for (auto& task : to_cancel) {
            task->cancel();
        }

        running_ = false;
        cleanup_cv_.notify_all();

        std::unique_ptr<scheduler::Scheduler> scheduler;
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            for (auto& [id, queued] : queued_tasks_) {
                queued.handle.cancel();
                queued.handle = {};
            }
            scheduler = std::move(scheduler_);
        }
        if (scheduler) scheduler->shutdown();

        if (cleanup_thread_.joinable()) {
            cleanup_thread_.join();
        }

        // Flush pending state saves to avoid dangling async work
        state_pool_.wait();
    }

    TaskId add_task(DownloadTask::Ptr task, TaskPriority priority) {
        if (!task) return INVALID_TASK_ID;

        std::lock_guard<std::mutex> lock(tasks_mutex_);

        TaskId id = task->id();
        if (id == INVALID_TASK_ID) {
            return INVALID_TASK_ID;
        }
        if (tasks_.find(id) != tasks_.end()) {
            return INVALID_TASK_ID;
        }
        task->set_priority(priority);
        bind_task_listener(task);
        tasks_[id] = std::move(task);

        // 不自动添加到队列，等待 start_task 调用

        // 如果启用了自动保存，保存状态（条件与路径读取在锁内完成）
        save_state_async();

        return id;
    }

    DownloadTask::Ptr get_task(TaskId id) const {
        std::lock_guard<std::mutex> lock(tasks_mutex_);
        auto it = tasks_.find(id);
        return it != tasks_.end() ? it->second : nullptr;
    }

    std::optional<TaskSnapshot> get_task_snapshot(TaskId id) const {
        auto task = get_task(id);
        if (!task) return std::nullopt;
        return task->snapshot(node_id_);
    }

    std::vector<TaskSnapshot> get_task_snapshots() const {
        auto tasks = get_all_tasks();
        std::vector<TaskSnapshot> result;
        result.reserve(tasks.size());
        for (const auto& task : tasks) result.push_back(task->snapshot(node_id_));
        return result;
    }

    const NodeId& node_id() const noexcept { return node_id_; }

    std::vector<DownloadTask::Ptr> get_all_tasks() const {
        std::lock_guard<std::mutex> lock(tasks_mutex_);
        std::vector<DownloadTask::Ptr> result;
        result.reserve(tasks_.size());

        for (const auto& [id, task] : tasks_) {
            result.push_back(task);
        }

        return result;
    }

    std::vector<DownloadTask::Ptr> get_tasks_by_status(TaskStatus status) const {
        std::lock_guard<std::mutex> lock(tasks_mutex_);
        std::vector<DownloadTask::Ptr> result;

        for (const auto& [id, task] : tasks_) {
            if (task->status() == status) {
                result.push_back(task);
            }
        }

        return result;
    }

    std::vector<DownloadTask::Ptr> get_active_tasks() const {
        std::lock_guard<std::mutex> lock(tasks_mutex_);
        std::vector<DownloadTask::Ptr> result;

        for (const auto& [id, task] : tasks_) {
            if (task->is_active()) {
                result.push_back(task);
            }
        }

        return result;
    }

    bool start_task(TaskId id, TaskPriority priority) {
        if (draining_) return false;
        auto task = get_task(id);
        if (!task || task->is_active() || task->is_finished()) {
            return false;
        }
        if (is_task_enqueued(id)) {
            return false;
        }

        if (task->status() == TaskStatus::Paused) {
            if (!task->prepare_restart_from_pause()) return false;
        }

        task->set_priority(priority);
        return enqueue_task(id, priority);
    }

    bool remove_task(TaskId id) {
        std::lock_guard<std::mutex> lock(tasks_mutex_);

        auto it = tasks_.find(id);
        if (it == tasks_.end()) {
            return false;
        }

        // 只能移除已完成的任务
        if (!it->second->is_finished()) {
            return false;
        }

        clear_enqueued_task(id);
        it->second->set_output_reservation({});
        tasks_.erase(it);

        // 如果启用了自动保存，保存状态（条件与路径读取在锁内完成）
        save_state_async();

        return true;
    }

    bool discard_unstarted_task(TaskId id) {
        std::lock_guard<std::mutex> tasks_lock(tasks_mutex_);
        const auto task_it = tasks_.find(id);
        if (task_it == tasks_.end() || task_it->second->is_active() ||
            task_it->second->status() != TaskStatus::Pending) {
            return false;
        }

        // A task queued for execution is no longer eligible for rollback.
        // Lock order matches start_task's task lookup followed by queue access.
        std::lock_guard<std::mutex> queue_lock(queue_mutex_);
        if (queued_tasks_.find(id) != queued_tasks_.end()) {
            return false;
        }
        task_it->second->set_output_reservation({});
        tasks_.erase(task_it);
        save_state_async();
        return true;
    }

    size_t cleanup_finished_tasks() {
        std::lock_guard<std::mutex> lock(tasks_mutex_);
        size_t count = 0;

        for (auto it = tasks_.begin(); it != tasks_.end();) {
            if (it->second->is_finished()) {
                clear_enqueued_task(it->first);
                it->second->set_output_reservation({});
                it = tasks_.erase(it);
                ++count;
            } else {
                ++it;
            }
        }

        return count;
    }

    // 置变化标志并唤醒清理线程：进行中的旧等待立即被打断，但变化轮
    // 只重新计时、不执行清扫——改周期绝不追加一次清扫（设大周期保留
    // 终态任务的宿主不希望 set 那一刻反向清掉它们）。标志位解决 notify
    // 落在清理线程非等待期（正在清扫/收尾）时丢失的问题。
    void set_cleanup_interval(std::chrono::seconds interval) {
        {
            std::lock_guard<std::mutex> lock(cleanup_mutex_);
            config_.cleanup_interval = interval;
            cleanup_interval_changed_.store(true, std::memory_order_release);
        }
        cleanup_cv_.notify_all();
    }

    bool start_task(TaskId id) {
        auto task = get_task(id);
        if (!task || task->is_active() || task->is_finished()) {
            return false;
        }

        return start_task(id, task->get_priority());
    }

    bool pause_task(TaskId id) {
        auto task = get_task(id);
        if (!task) return false;

        clear_enqueued_task(id);

        // 从活动任务中移除
        {
            std::lock_guard<std::mutex> lock(active_mutex_);
            active_tasks_.erase(id);
        }

        // 暂停任务
        task->pause();

        return true;
    }

    bool queue_replacement(const DownloadTask::Ptr& previous, const TaskSnapshot& expected,
                           const DownloadTask::Ptr& next) {
        if (!previous || !next || previous->id() != next->id() ||
            next->status() != TaskStatus::Pending || next->output_path() != expected.output_path)
            return false;
        const auto id = previous->id();
        std::scoped_lock lock(tasks_mutex_, queue_mutex_);
        const auto it = tasks_.find(id);
        if (draining_ || it == tasks_.end() || it->second != previous ||
            queued_tasks_.count(id) || attempts_.count(id)) return false;
        const auto now = previous->snapshot(node_id_);
        if (now.status != expected.status || now.generation != expected.generation ||
            now.revision != expected.revision || now.output_path != expected.output_path ||
            (now.status != TaskStatus::Paused && now.status != TaskStatus::Failed)) return false;
        const auto reservation = previous->output_reservation();
        if (!reservation) return false;
        bind_task_listener(next);
        const auto sequence = ++queue_sequence_;
        queued_tasks_.emplace(id, QueuedTask{sequence, now.priority, {}});
        try {
            schedule_task_locked(id, sequence, now.priority);
        } catch (...) {
            queued_tasks_.erase(id);
            next->set_listener(nullptr);
            throw;
        }
        next->set_output_reservation(reservation);
        previous->set_listener(nullptr);
        previous->bind_checkpoint_sink({}, {});
        previous->set_output_reservation({});
        it->second = next;
        save_state_async();
        return true;
    }

    bool resume_task(TaskId id) {
        auto task = get_task(id);
        if (!task || task->status() != TaskStatus::Paused) return false;

        return start_task(id, task->get_priority());
    }

    bool cancel_task(TaskId id) {
        auto task = get_task(id);
        if (!task) return false;

        clear_enqueued_task(id);

        // 从活动任务中移除
        {
            std::lock_guard<std::mutex> lock(active_mutex_);
            active_tasks_.erase(id);
        }

        // 取消任务
        return task->cancel();
    }

    std::vector<TaskId> drain_for_shutdown(std::chrono::milliseconds timeout) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            draining_ = true;
            for (auto& entry : queued_tasks_) entry.second.handle.cancel();
            queued_tasks_.clear();
        }
        // Do not wait inside pause_and_wait(): an in-flight output commit
        // could otherwise consume the entire deadline before the timed wait.
        // The worker publishes Paused after unwinding its write barrier.
        for (const auto& task : get_all_tasks()) {
            if (task->is_finished() || task->status() == TaskStatus::Paused) continue;
            task->request_pause();
            if (task->status() == TaskStatus::Pending) {
                task->apply_pause_if_requested(task->generation());
            }
        }
        std::unique_lock<std::mutex> lock(queue_mutex_);
        idle_.wait_until(lock, deadline, [this] { return attempts_.empty(); });
        return {attempts_.begin(), attempts_.end()};
    }

    void pause_all() {
        auto all_tasks = get_all_tasks();
        for (auto& task : all_tasks) {
            if (task->status() == TaskStatus::Pending || task->status() == TaskStatus::Downloading ||
                task->status() == TaskStatus::Preparing) {
                pause_task(task->id());
            }
        }
    }

    void resume_all() {
        auto paused_tasks = get_tasks_by_status(TaskStatus::Paused);
        for (auto& task : paused_tasks) {
            resume_task(task->id());
        }
    }

    void cancel_all() {
        auto tasks = get_all_tasks();
        for (auto& task : tasks) {
            cancel_task(task->id());
        }
    }

    bool wait_all(std::chrono::milliseconds timeout) {
        auto start_time = std::chrono::steady_clock::now();

        while (true) {
            {
                std::lock_guard<std::mutex> lock(tasks_mutex_);
                bool all_finished = std::all_of(
                    tasks_.begin(), tasks_.end(),
                    [](const auto& pair) { return pair.second->is_finished(); });

                if (all_finished) return true;
            }

            if (timeout != std::chrono::milliseconds::max()) {
                auto elapsed = std::chrono::steady_clock::now() - start_time;
                if (elapsed >= timeout) return false;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    size_t get_queue_size() const {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        return queued_tasks_.size();
    }

    size_t get_active_task_count() const {
        std::lock_guard<std::mutex> lock(active_mutex_);
        return active_tasks_.size();
    }

    size_t get_max_concurrent_tasks() const {
        return max_concurrent_tasks_.load(std::memory_order_relaxed);
    }

    void set_max_concurrent_tasks(size_t max_tasks) {
        const auto limit = std::max<size_t>(1, max_tasks);
        max_concurrent_tasks_.store(limit, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (scheduler_) scheduler_->set_concurrency_limit(limit);
    }

    void set_global_speed_source(std::atomic<std::uint64_t>* source) {
        global_speed_source_ = source;
    }

    void set_bandwidth_budget(std::shared_ptr<BandwidthBudget> budget) {
        bandwidth_budget_ = std::move(budget);
    }

    void set_protocol_registry(ProtocolRegistry* registry) {
        protocol_registry_ = registry;
    }

    void set_output_factory(DownloadOutputFactory factory) {
        std::lock_guard<std::mutex> lock(session_dep_mutex_);
        config_.output_factory = std::move(factory);
    }

    void set_pull_source_provider(
        std::function<std::vector<std::string>(const std::string&)> provider) {
        std::lock_guard<std::mutex> lock(session_dep_mutex_);
        config_.pull_source_provider = std::move(provider);
    }

    void set_segment_bitmap_store(SegmentBitmapStore store) {
        std::lock_guard<std::mutex> lock(session_dep_mutex_);
        config_.segment_bitmap_store = std::move(store);
    }

    bool adjust_task_priority(TaskId id, TaskPriority priority) {
        auto task = get_task(id);
        if (!task) return false;

        // 更新任务对象的优先级
        task->set_priority(priority);

        if (is_task_enqueued(id)) {
            enqueue_task(id, priority);
        }
        return true;
    }

    TaskManager::Statistics get_statistics() const {
        std::lock_guard<std::mutex> lock(tasks_mutex_);
        TaskManager::Statistics stats;

        stats.total_tasks = tasks_.size();

        for (const auto& [id, task] : tasks_) {
            switch (task->status()) {
                case TaskStatus::Pending:
                    stats.pending_tasks++;
                    break;
                case TaskStatus::Preparing:
                case TaskStatus::Downloading:
                    stats.downloading_tasks++;
                    stats.total_speed += task->speed();
                    break;
                case TaskStatus::Paused:
                    stats.paused_tasks++;
                    break;
                case TaskStatus::Completed:
                    stats.completed_tasks++;
                    stats.total_downloaded += task->downloaded_bytes();
                    break;
                case TaskStatus::Failed:
                    stats.failed_tasks++;
                    break;
                case TaskStatus::Cancelled:
                    stats.cancelled_tasks++;
                    break;
            }
        }

        return stats;
    }

    bool save_state(const std::string& file_path) {
        std::ofstream file(file_path, std::ios::binary | std::ios::trunc);
        if (!file.is_open()) {
            return false;
        }

        file << kTaskManagerStateMagic << " " << kTaskManagerStateVersion << " "
             << kTaskCheckpointVersion << "\n";

        // 保存任务状态
        std::lock_guard<std::mutex> lock(tasks_mutex_);
        for (const auto& [id, task] : tasks_) {
            const auto& options = task->options();

            // 逐字段独立语句：输出格式（空格分隔、顺序）与序列化契约不变，
            // 但消除单语句跨多行的 gcc 行归属测量伪影
            auto write_quoted = [&file](const std::string& value) {
                file << std::quoted(value) << " ";
            };
            file << "task " << id << " ";
            file << static_cast<int>(task->status()) << " ";
            file << task->downloaded_bytes() << " ";
            file << task->total_bytes() << " ";
            file << task->speed() << " ";
            file << static_cast<int>(task->get_priority()) << " ";
            write_quoted(task->url());
            write_quoted(task->output_path());
            write_quoted(task->error_message());
            file << options.max_connections << " ";
            file << options.timeout_seconds << " ";
            file << options.max_retries << " ";
            file << options.retry_delay_seconds << " ";
            write_quoted(options.output_directory);
            write_quoted(options.output_filename);
            file << options.speed_limit << " ";
            file << (options.resume_enabled ? 1 : 0) << " ";
            write_quoted(options.user_agent);
            write_quoted(options.proxy);
            write_quoted(options.proxy_type);
            write_quoted(options.proxy_username);
            write_quoted(options.proxy_password);
            file << (options.verify_ssl ? 1 : 0) << " ";
            write_quoted(options.referer);
            write_quoted(options.cookie_file);
            write_quoted(options.cookie_jar);
            file << options.min_segment_size << " ";
            file << (options.adaptive_segment_sizing ? 1 : 0) << " ";
            file << options.progress_interval_ms << " ";
            file << (options.create_directory ? 1 : 0) << " ";
            file << (options.overwrite_existing ? 1 : 0) << " ";
            file << (options.auto_file_renaming ? 1 : 0) << " ";
            file << (options.conditional_get ? 1 : 0) << " ";
            write_quoted(options.client_certificate);
            write_quoted(options.client_private_key);
            file << options.headers.size();

            for (const auto& [k, v] : options.headers) {
                file << " " << std::quoted(k) << " " << std::quoted(v);
            }
            file << "\n";
        }

        return true;
    }

    bool load_state(const std::string& file_path) {
        std::ifstream file(file_path, std::ios::binary);
        if (!file.is_open()) {
            return false;
        }

        std::string magic;
        if (!(file >> magic)) {
            return false;
        }

        if (magic != kTaskManagerStateMagic) {
            // Invalid magic - reject the file
            return false;
        }

        int version = 0;
        if (!(file >> version) || version < 1 || version > kTaskManagerStateVersion) {
            return false;
        }
        // v5 起在头部携带共享检查点契约版本；旧档省略该字段，按 v1 契约读取。
        const auto checkpoint_pos = file.tellg();
        int checkpoint_version = kTaskCheckpointVersion;
        if (file >> checkpoint_version) {
            if (checkpoint_version != kTaskCheckpointVersion) {
                return false;
            }
        } else {
            file.clear();
            file.seekg(checkpoint_pos);
        }

        // Clear existing state
        {
            std::lock_guard<std::mutex> lock(tasks_mutex_);
            tasks_.clear();
        }
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            for (auto& [id, queued] : queued_tasks_) queued.handle.cancel();
            queued_tasks_.clear();
            queue_sequence_ = 0;
        }
        {
            std::lock_guard<std::mutex> lock(active_mutex_);
            active_tasks_.clear();
        }

        // Read task lines
        std::string line;
        std::getline(file, line); // consume remainder of header line
        while (std::getline(file, line)) {
            if (line.empty()) continue;

            std::istringstream in(line);
            std::string tag;
            if (!(in >> tag) || tag != "task") {
                // Invalid line format - reject the file
                return false;
            }

            // Read basic task data
            TaskId id = INVALID_TASK_ID;
            std::string url, output_path, error_message;
            Bytes downloaded_bytes = 0, total_bytes = 0;
            BytesPerSecond speed = 0;
            int status_int = 0;
            int priority_int = static_cast<int>(TaskPriority::Normal);

            if (!read_task_data(in, version, id, url, output_path, error_message,
                                downloaded_bytes, total_bytes, speed, status_int,
                                priority_int)) {
                continue;
            }

            // Read download options
            DownloadOptions options;
            if (!read_download_options(in, version, options)) {
                continue;
            }

            // Validate and create task
            if (id == INVALID_TASK_ID || url.empty()) {
                continue;
            }

            TaskStatus status = TaskStatus::Pending;
            if (status_int >= 0 && status_int <= 6) {
                status = static_cast<TaskStatus>(status_int);
            }
            status = sanitize_status_for_restore(status);
            const auto priority = sanitize_priority_for_restore(priority_int);

            auto task = std::make_shared<DownloadTask>(id, url, options);
            bind_task_listener(task);  // Set listener first before any operations
            task->set_priority(priority);
            task->set_output_path(output_path);
            if (!error_message.empty()) {
                task->set_error(error_message);
            }
            task->update_progress(downloaded_bytes, total_bytes, speed);
            task->set_status(status);

            {
                std::lock_guard<std::mutex> lock(tasks_mutex_);
                if (tasks_.find(id) != tasks_.end()) {
                    continue;
                }
                tasks_[id] = task;  // Don't move, just assign
            }
        }

        return true;
    }

    void set_state_file(const std::string& file_path) {
        std::lock_guard<std::mutex> lock(state_file_mutex_);
        config_.state_file = file_path;
    }

    bool is_running() const {
        return running_;
    }

    // IEventListener 实现——事件分发与活动集合维护委托给独立事件桥
    void on_status_changed(TaskId task_id, TaskStatus old_status, TaskStatus new_status) override {
        event_bridge_.on_status_changed(task_id, old_status, new_status);
    }

    void on_progress(const ProgressInfo& progress) override {
        event_bridge_.on_progress(progress);
    }

    void on_error(TaskId task_id, const std::string& error_message) override {
        event_bridge_.on_error(task_id, error_message);
    }

    void on_file_info(TaskId task_id, const FileInfo& info) override {
        event_bridge_.on_file_info(task_id, info);
    }

    BytesPerSecond query_speed_limit(TaskId task_id) override {
        // 全局限速按最大并发槽位均摊：并发任务数不会超过槽位数，
        // 每任务 ≤ 全局/槽位 即可保证总速率不超全局限制
        BytesPerSecond limit = 0;
        if (global_speed_source_) {
            const BytesPerSecond global =
                global_speed_source_->load(std::memory_order_relaxed);
            if (global > 0) {
                limit = global / max_concurrent_tasks_.load(std::memory_order_relaxed);
            }
        }

        // 任务自身限速更严格时以任务为准
        if (auto task = get_task(task_id)) {
            const auto own = task->options().speed_limit;
            if (own > 0 && (limit == 0 || own < limit)) {
                limit = own;
            }
        }
        return limit;
    }

    TransferBudgetContext query_transfer_budgets(TaskId task_id) override {
        TransferBudgetContext context;
        context.task_key = node_id_ + ":" + std::to_string(task_id);
        context.flow_budget = flow_budget_;
        context.pending_write_budget = write_budget_;
        context.bandwidth_budget = bandwidth_budget_;
        if (auto task = get_task(task_id)) {
            context.flow_weight = static_cast<std::uint32_t>(
                1 + std::max(0, static_cast<int>(task->get_priority())));
        }
        return context;
    }

private:
    static NodeId generate_node_id() {
        try {
            std::random_device random;
            std::ostringstream id;
            id << std::hex << std::setfill('0');
            for (int i = 0; i < 4; ++i) {
                id << std::setw(8) << static_cast<std::uint32_t>(random());
            }
            return id.str();
        } catch (...) {
            // Keep construction available on platforms without an entropy
            // provider. This fallback is an instance label, not a credential.
        }
        static std::atomic<std::uint64_t> next_id{1};
        const auto sequence = next_id.fetch_add(1, std::memory_order_relaxed);
        static const auto process_epoch = std::chrono::system_clock::now()
                                              .time_since_epoch().count();
        return "runtime-" + std::to_string(process_epoch) + "-" + std::to_string(sequence);
    }

    struct QueuedTask {
        std::uint64_t sequence = 0;
        TaskPriority priority = TaskPriority::Normal;
        scheduler::WorkHandle handle;
    };

    static scheduler::Scheduler::Priority to_scheduler_priority(TaskPriority priority) {
        return static_cast<scheduler::Scheduler::Priority>(static_cast<int>(priority));
    }

    // Called with queue_mutex_ held. The generation check rejects work that
    // raced with reprioritization, pause, cancellation, or removal.
    void schedule_task_locked(TaskId id, std::uint64_t sequence, TaskPriority priority) {
        if (!scheduler_ || !running_) return;
        auto handle = scheduler_->submit_cancellable(
            [this, id, sequence](const scheduler::CancellationToken& token) {
                if (!token.stop_requested()) run_scheduled_task(id, sequence);
            }, to_scheduler_priority(priority));
        auto it = queued_tasks_.find(id);
        if (it != queued_tasks_.end() && it->second.sequence == sequence) {
            it->second.handle = std::move(handle);
        } else {
            handle.cancel();
        }
    }

    void run_scheduled_task(TaskId id, std::uint64_t sequence) {
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            auto it = queued_tasks_.find(id);
            if (it == queued_tasks_.end() || it->second.sequence != sequence) return;
            attempts_.insert(id);
            queued_tasks_.erase(it);
        }
        struct FinishAttempt {
            Impl& owner;
            TaskId id;
            ~FinishAttempt() {
                std::lock_guard<std::mutex> lock(owner.queue_mutex_);
                owner.attempts_.erase(owner.attempts_.find(id));
                if (owner.attempts_.empty()) owner.idle_.notify_all();
            }
        } finish{*this, id};

        auto task = get_task(id);
        if (!task || task->is_finished() || task->is_active() ||
            task->status() != TaskStatus::Pending) return;

        TaskGeneration generation{};
        if (!task->begin_scheduled_attempt(generation)) return;
        task->mark_started();
        try {
            auto handler = task->get_handler();
            const std::string protocol_hint = task->options().protocol_hint;
            const bool native_route = protocol_registry_ &&
                protocol_registry_->has_native_protocol_for_url(task->url(), protocol_hint);
            if (!handler && !native_route) throw std::runtime_error("No protocol handler available for task");
            ITransferSessionProvider* provider = nullptr;
            if (!native_route) {
                provider = dynamic_cast<ITransferSessionProvider*>(handler.get());
                if (!provider) {
                    throw UnsupportedProtocolException(
                        "Protocol handler does not provide a TransferSession");
                }
            }
            {
                TransferSessionParameters parameters;
                parameters.task = TaskKey{node_id_, id};
                parameters.generation = generation;
                parameters.url = task->url();
                parameters.output_path = task->output_path();
                parameters.file_info = task->file_info();
                parameters.options = task->options();
                {
                    std::lock_guard<std::mutex> lk(session_dep_mutex_);
                    parameters.output_factory = config_.output_factory;
                    parameters.pull_source_provider = config_.pull_source_provider;
                    parameters.segment_bitmap_store = config_.segment_bitmap_store;
                }
                parameters.rate_limit = query_speed_limit(id);
                parameters.rate_limit_provider = [this, id] {
                    return query_speed_limit(id);
                };
                parameters.pause_requested_provider = [task] {
                    return task->pause_requested();
                };
                parameters.stop_seeding_requested_provider = [task] {
                    return task->stop_seeding_requested();
                };
                parameters.max_connections = static_cast<std::uint32_t>(
                    std::min<std::size_t>(task->options().max_connections,
                                          std::numeric_limits<std::uint32_t>::max()));
                parameters.flow_weight = static_cast<std::uint32_t>(
                    1 + std::max(0, static_cast<int>(task->get_priority())));
                parameters.flow_budget = flow_budget_;
                parameters.max_buffered_bytes = config_.max_buffered_write_bytes;
                parameters.write_buffer_budget = write_budget_;
                parameters.bandwidth_budget = bandwidth_budget_;
                auto session = native_route
                    ? protocol_registry_->create_native_session(task->url(), parameters, protocol_hint)
                    : provider->create_session(parameters);
                if (!session) {
                    throw std::logic_error(
                        "Protocol handler declined a TransferSession mode");
                }
                if (session->parameters().task != parameters.task ||
                    session->parameters().generation != generation) {
                    throw std::runtime_error("Transfer session identity does not match its task attempt");
                }

                auto writes = std::make_shared<TransferWriteBarrier>();
                if (!task->set_write_barrier(generation, writes)) {
                    throw std::runtime_error("Unable to bind transfer write barrier to task attempt");
                }
                struct BarrierCleanup {
                    DownloadTask::Ptr task;
                    TaskGeneration generation;
                    bool active = true;
                    void clear() {
                        if (!active) return;
                        task->clear_write_barrier(generation);
                        active = false;
                    }
                    ~BarrierCleanup() { clear(); }
                } cleanup{task, generation};
                TransferEventGate gate(parameters.task, generation,
                    [this, task](const TransferEvent& event) { apply_transfer_event(task, event); },
                    [task, writes, generation](const TransferEvent& event) {
                        // DLC-104i: reject all events from old generations once generation advanced (including late Paused),
                        // prevent late callbacks from old generation resetting a quickly resumed new task back to paused.
                        if (task->generation() != generation) return false;
                        // DLC-104i: when task is Pending (not yet in new generation session->run),
                        // can only be a late callback from previous generation session; current generation already set Downloading before run.
                        if (task->status() == TaskStatus::Pending) return false;
                        // DLC-103f: once cancel_and_wait() has drained the
                        // attempt barrier, the cancel owns the outcome — a
                        // terminal event the session emits afterwards is
                        // late and must not overwrite it. Events emitted
                        // while a write is still inside the barrier are the
                        // publication the cancel is draining, so they pass
                        // (that is how a commit that finished first keeps
                        // its Completed status).
                        if ((event.kind == TransferEventKind::Completed ||
                             event.kind == TransferEventKind::Failed) &&
                            writes->cancelled_and_drained())
                            return false;
                        if (task->cancellation_requested() &&
                            event.kind != TransferEventKind::Cancelled) return false;
                        // A pause closes admission, but an already admitted
                        // publication must still be able to commit its terminal event.
                        if (task->pause_requested() && !writes->publishing() &&
                            (event.kind == TransferEventKind::Progress ||
                             event.kind == TransferEventKind::Telemetry ||
                             event.kind == TransferEventKind::Verification ||
                             event.kind == TransferEventKind::OutputReady ||
                             event.kind == TransferEventKind::Completed)) return false;
                        return true;
                    });
                TransferEventEmitter events(parameters.task, generation, gate);
                // A pause can finish after resume_task has already queued a
                // fresh attempt. In that window the old generation still sees
                // pause_requested=true, but Pending belongs to the queued
                // resume and must not be overwritten by the old worker.
                const auto pause_still_applies = [task, generation] {
                    return task->generation() == generation &&
                           task->pause_requested() &&
                           !task->cancellation_requested() &&
                           task->status() != TaskStatus::Pending &&
                           !task->is_finished();
                };
                try {
                    session->run(events, *writes, [task, writes] {
                        return task->cancellation_requested() || task->pause_requested() ||
                               writes->closed();
                    });
                    if (pause_still_applies()) {
                        cleanup.clear();
                        events.emit(TransferEventKind::Paused, task->downloaded_bytes(),
                                    task->total_bytes(), 0);
                    }
                } catch (const std::exception& e) {
                    if (pause_still_applies()) {
                        cleanup.clear();
                        events.emit(TransferEventKind::Paused, task->downloaded_bytes(),
                                    task->total_bytes(), 0);
                    } else if (!task->cancellation_requested()) {
                        events.emit(TransferEventKind::Failed, task->downloaded_bytes(),
                                    task->total_bytes(), 0, e.what());
                    }
                } catch (...) {
                    if (pause_still_applies()) {
                        cleanup.clear();
                        events.emit(TransferEventKind::Paused, task->downloaded_bytes(),
                                    task->total_bytes(), 0);
                    } else if (!task->cancellation_requested()) {
                        events.emit(TransferEventKind::Failed, task->downloaded_bytes(),
                                    task->total_bytes(), 0, "Unknown transfer session failure");
                    }
                }
                return;
            }
        } catch (const std::exception& e) {
            task->set_error(generation, e.what());
            task->set_status(generation, TaskStatus::Failed);
        } catch (...) {
            task->set_error(generation, "Unknown protocol handler failure");
            task->set_status(generation, TaskStatus::Failed);
        }
    }

    static void apply_transfer_event(const DownloadTask::Ptr& task,
                                     const TransferEvent& event) {
        if (event.seed_info) task->update_seed_info(*event.seed_info);
        if (event.peer_counts) task->update_peer_counts(*event.peer_counts);
        switch (event.kind) {
            case TransferEventKind::Preparing:
                task->set_status(event.generation, TaskStatus::Preparing);
                break;
            case TransferEventKind::Progress:
                task->update_progress(event.generation, event.downloaded, event.total,
                                      event.speed);
                break;
            case TransferEventKind::FileInfo:
                if (event.file_info) task->set_file_info(*event.file_info);
                break;
            case TransferEventKind::OutputReady:
                task->set_output_path(event.generation, event.value);
                break;
            case TransferEventKind::Telemetry:
                break;
            case TransferEventKind::Verification:
                if (event.verification_info) {
                    task->update_verification(*event.verification_info);
                } else {
                    task->clear_verification();
                }
                break;
            case TransferEventKind::Completed:
                task->set_status(event.generation, TaskStatus::Completed);
                break;
            case TransferEventKind::Failed:
                task->set_error(event.generation, event.value);
                task->set_status(event.generation, TaskStatus::Failed);
                break;
            case TransferEventKind::Paused:
                task->apply_pause_if_requested(event.generation);
                break;
            case TransferEventKind::Cancelled:
                task->set_status(event.generation, TaskStatus::Cancelled);
                break;
        }
    }

    void cleanup_loop() {
        while (running_) {
            {
                std::unique_lock<std::mutex> lock(cleanup_mutex_);
                cleanup_cv_.wait_for(lock, config_.cleanup_interval, [this] {
                    return !running_ ||
                           cleanup_interval_changed_.load(std::memory_order_acquire);
                });
            }
            if (!running_) {
                break;
            }
            // 周期变化轮：仅按新周期重新计时，跳过清扫
            if (cleanup_interval_changed_.exchange(false)) {
                continue;
            }

            // 清理完成的任务
            cleanup_finished_tasks();

            // 保存状态（条件与路径读取在锁内完成）
            save_state_async();
        }
    }

    void save_state_async() {
        // 在锁下一次性读取 auto_save_state 与 state_file 快照：
        // set_state_file 可能由宿主线程并发调用，不能让异步 lambda 直接
        // 触碰 config_，否则读到的路径与写入存在数据竞争。
        std::string path;
        {
            std::lock_guard<std::mutex> lock(state_file_mutex_);
            if (!config_.auto_save_state || config_.state_file.empty()) {
                return;
            }
            path = config_.state_file;
        }

        // A save already in flight must not drop this request: mark the state
        // dirty so the worker loops and takes a fresh snapshot after its
        // current pass instead of silently losing the mutation.
        state_save_dirty_.store(true, std::memory_order_release);
        bool expected = false;
        if (!state_save_scheduled_.compare_exchange_strong(expected, true)) {
            return;
        }

        try {
            state_pool_.submit([this, path] {
                for (;;) {
                    state_save_dirty_.store(false, std::memory_order_release);
                    save_state(path);
                    if (state_save_dirty_.load(std::memory_order_acquire)) continue;
                    state_save_scheduled_.store(false, std::memory_order_release);
                    // Close the race: a mutation may have set dirty after the
                    // load above but before the schedule flag was cleared.
                    if (!state_save_dirty_.load(std::memory_order_acquire)) break;
                    if (state_save_scheduled_.exchange(true, std::memory_order_acq_rel)) {
                        break;  // another caller re-claimed the schedule slot
                    }
                }
            });
        } catch (...) {
            // The pool only rejects work after stop(); auto-save is best effort.
            state_save_scheduled_.store(false, std::memory_order_release);
        }
    }

    bool enqueue_task(TaskId id, TaskPriority priority) {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (draining_) return false;
        const auto sequence = ++queue_sequence_;
        auto it = queued_tasks_.find(id);
        if (it != queued_tasks_.end()) it->second.handle.cancel();
        queued_tasks_.insert_or_assign(id, QueuedTask{sequence, priority, {}});
        schedule_task_locked(id, sequence, priority);
        return true;
    }

    [[nodiscard]] bool is_task_enqueued(TaskId id) const {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        return queued_tasks_.find(id) != queued_tasks_.end();
    }

    void clear_enqueued_task(TaskId id) {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        auto it = queued_tasks_.find(id);
        if (it != queued_tasks_.end()) {
            it->second.handle.cancel();
            queued_tasks_.erase(it);
        }
    }

    TaskManagerConfig config_;
    /// 保护 config_.state_file 的并发读写（set_state_file vs 异步保存）
    mutable std::mutex state_file_mutex_;
    NodeId node_id_;
    std::atomic<size_t> max_concurrent_tasks_{1};
    /// 引擎全局限速原子（DownloadEngine::Impl 持有，非拥有）
    std::atomic<std::uint64_t>* global_speed_source_ = nullptr;

    // 任务存储
    mutable std::mutex tasks_mutex_;
    std::unordered_map<TaskId, DownloadTask::Ptr> tasks_;

    // 所有注入过本 Impl 作为 listener 的任务（弱引用，不延长生命周期）
    detail::TaskListenerRegistry listener_registry_;

    // 任务队列
    mutable std::mutex queue_mutex_;
    std::unordered_map<TaskId, QueuedTask> queued_tasks_;
    std::uint64_t queue_sequence_ = 0;
    std::condition_variable idle_;
    // A fast resume can overlap the previous attempt's cleanup.
    std::unordered_multiset<TaskId> attempts_;
    std::atomic<bool> draining_{false};
    std::unique_ptr<scheduler::Scheduler> scheduler_;
    std::shared_ptr<DataFlowBudget> flow_budget_;
    std::shared_ptr<PendingWriteBudget> write_budget_;
    std::shared_ptr<BandwidthBudget> bandwidth_budget_;
    ProtocolRegistry* protocol_registry_ = nullptr;
    std::mutex session_dep_mutex_;

    // 清理线程唤醒
    mutable std::mutex cleanup_mutex_;
    std::condition_variable cleanup_cv_;
    // set_cleanup_interval 变化标志：打断旧等待并令变化轮跳过清扫
    std::atomic<bool> cleanup_interval_changed_{false};

    // 活动任务
    mutable std::mutex active_mutex_;
    std::unordered_set<TaskId> active_tasks_;

    // 工作线程
    std::atomic<bool> running_;
    /// Event-facing responsibilities extracted from Impl; references the
    /// active set and mutex declared above.
    detail::TaskManagerEventBridge event_bridge_;
    std::thread cleanup_thread_;

    // Async state saving (must be destroyed before other members)
    std::atomic<bool> state_save_scheduled_{false};
    /// Set by every save request; the worker re-saves while it stays set so a
    /// mutation that lands during an in-flight save is never dropped.
    std::atomic<bool> state_save_dirty_{false};
    internal::ThreadPool state_pool_;
};

} // namespace falcon
