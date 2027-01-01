// Falcon Download Task - Core Implementation
// Copyright (c) 2025 Falcon Project

#include <falcon/download_task.hpp>
#include <falcon/protocol_handler.hpp>
#include <falcon/transfer_session.hpp>

#include <limits>
#include <stdexcept>

namespace falcon {

DownloadTask::DownloadTask(TaskId id, std::string url, DownloadOptions options)
    : id_(id), url_(std::move(url)), options_(std::move(options)) {
    file_info_.url = url_;
    file_info_.expected_sha256 = options_.expected_sha256;
}

DownloadTask::~DownloadTask() {
    // Ensure task is cancelled if still active
    if (is_active()) {
        cancel();
    }
}

float DownloadTask::progress() const noexcept {
    Bytes total = total_bytes_.load();
    if (total == 0) {
        return 0.0f;
    }
    Bytes downloaded = downloaded_bytes_.load();
    return static_cast<float>(downloaded) / static_cast<float>(total);
}

Duration DownloadTask::elapsed() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (start_time_ == TimePoint{}) {
        return Duration::zero();
    }
    if (is_finished()) {
        return last_progress_time_ - start_time_;
    }
    return std::chrono::steady_clock::now() - start_time_;
}

TimePoint DownloadTask::start_time() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return start_time_;
}

Duration DownloadTask::estimated_remaining() const noexcept {
    BytesPerSecond spd = current_speed_.load();
    if (spd == 0) {
        return Duration::zero();
    }

    Bytes total = total_bytes_.load();
    Bytes downloaded = downloaded_bytes_.load();
    if (total <= downloaded) {
        return Duration::zero();
    }

    Bytes remaining = total - downloaded;
    auto seconds = remaining / spd;
    return std::chrono::seconds(seconds);
}

bool DownloadTask::is_active() const noexcept {
    TaskStatus s = status_.load();
    return s == TaskStatus::Downloading || s == TaskStatus::Preparing;
}

bool DownloadTask::is_finished() const noexcept {
    TaskStatus s = status_.load();
    return s == TaskStatus::Completed || s == TaskStatus::Failed ||
           s == TaskStatus::Cancelled;
}

void DownloadTask::request_pause() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (write_barrier_) write_barrier_->close_for_pause();
    pause_requested_.store(true);
}

bool DownloadTask::pause() {
    TaskStatus current = status_.load();
    if (current != TaskStatus::Downloading && current != TaskStatus::Preparing && current != TaskStatus::Pending) {
        return false;
    }

    // 如果是 Pending 状态，直接设置为 Paused
    if (current == TaskStatus::Pending) {
        set_status(TaskStatus::Paused);
        return true;
    }

    request_pause();

    std::shared_ptr<TransferWriteBarrier> barrier;
    std::shared_ptr<IProtocolHandler> handler;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        barrier = write_barrier_;
        handler = handler_;
    }
    if (barrier) barrier->pause_and_wait();

    // DLC-104i: native TransferSession only consults execution generation predicate (pause_requested_) and
    // write barrier control; never call legacy handler->pause control API.
    if (handler && dynamic_cast<ITransferSessionProvider*>(handler.get())) {
        apply_pause_if_requested(generation());
    } else if (handler) {
        handler->pause(shared_from_this());
    } else {
        // No handler, directly set status to paused
        set_status(TaskStatus::Paused);
    }

    return true;
}

bool DownloadTask::resume() {
    TaskStatus current = status_.load();
    if (current != TaskStatus::Paused) {
        return false;
    }

    // A session is attempt-scoped; its manager must schedule the next
    // generation instead of asking the finished session to resume in place.
    if (handler_ && dynamic_cast<ITransferSessionProvider*>(handler_.get())) return false;

    pause_requested_.store(false);

    if (handler_) {
        std::shared_ptr<IEventListener> listener;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            listener = listener_;
        }
        handler_->resume(shared_from_this(), listener.get());
    } else {
        // No handler, directly set status back to downloading
        set_status(TaskStatus::Downloading);
    }

    return true;
}

bool DownloadTask::cancel() {
    if (is_finished()) {
        return false;
    }

    std::shared_ptr<TransferWriteBarrier> barrier;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        barrier = write_barrier_;
    }
    if (barrier) barrier->cancel_and_wait();

    // A publication already inside the attempt barrier owns the result. Let
    // its terminal events finish before making cancellation observable.
    if (is_finished()) return false;
    request_cancel();

    std::shared_ptr<IProtocolHandler> handler;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        handler = handler_;
    }
    // DLC-104i: native session cancel only via generation cancel predicate (cancel_requested_) and
    // drained write barrier; no longer calls legacy handler->cancel.
    if (handler && !dynamic_cast<ITransferSessionProvider*>(handler.get())) {
        // weak_from_this(): cancel() is also reachable from the destructor,
        // where shared_from_this() would throw bad_weak_ptr.
        if (auto self = weak_from_this().lock()) {
            handler->cancel(self);
        }
    }

    set_status(TaskStatus::Cancelled);
    return true;
}

void DownloadTask::request_stop_seeding() noexcept {
    stop_seeding_requested_.store(true);
    try {
        if (auto handler = get_handler()) {
            handler->request_stop_seeding(id_);
        }
    } catch (...) {
        // The local request flag remains authoritative for legacy handlers.
    }
}

void DownloadTask::wait() {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [this] { return is_finished(); });
}

bool DownloadTask::wait_for(Duration timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, timeout, [this] { return is_finished(); });
}

void DownloadTask::set_handler(std::shared_ptr<IProtocolHandler> handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    handler_ = std::move(handler);
}

std::shared_ptr<IProtocolHandler> DownloadTask::get_handler() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return handler_;
}

void DownloadTask::set_listener(IEventListener* listener) {
    std::lock_guard<std::mutex> lock(mutex_);
    listener_ = std::shared_ptr<IEventListener>(std::shared_ptr<void>{}, listener);
}

void DownloadTask::set_scoped_listener(std::shared_ptr<IEventListener> listener) {
    std::lock_guard<std::mutex> lock(mutex_);
    listener_ = std::move(listener);
}

void DownloadTask::set_status(TaskStatus new_status) {
    (void)set_status(generation(), new_status);
}

bool DownloadTask::set_status(TaskGeneration generation, TaskStatus new_status) {
    TaskStatus old_status;
    std::shared_ptr<IEventListener> listener;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation != generation_) return false;
        if (between_attempts_ && new_status != TaskStatus::Paused &&
            !(new_status == TaskStatus::Cancelled && cancel_requested_.load())) return false;
        old_status = status_.load();
        if (old_status == TaskStatus::Paused && pause_requested_.load() &&
            (new_status == TaskStatus::Completed || new_status == TaskStatus::Failed)) return false;
        if (!TaskStateMachine::can_transition(old_status, new_status)) return false;
        if (new_status == TaskStatus::Completed) {
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            std::int64_t expected = 0;
            completed_at_epoch_.compare_exchange_strong(expected, now);
        }
        status_.store(new_status);
        ++revision_;
        checkpoint_locked();
        listener = listener_;
    }

    if (listener) listener->on_status_changed(id_, old_status, new_status);

    // Notify waiters if finished
    if (new_status == TaskStatus::Completed || new_status == TaskStatus::Failed ||
        new_status == TaskStatus::Cancelled) {
        std::lock_guard<std::mutex> lock(mutex_);
        cv_.notify_all();
    }
    return true;
}

void DownloadTask::update_progress(Bytes downloaded, Bytes total,
                                   BytesPerSecond speed) {
    std::shared_ptr<IEventListener> listener;
    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        downloaded_bytes_.store(downloaded);
        total_bytes_.store(total);
        current_speed_.store(speed);
        last_progress_time_ = std::chrono::steady_clock::now();
        ++revision_;
        listener = listener_;
        const bool final_update = total > 0 && downloaded >= total;
        notify = (listener || !checkpoint_sink_.expired()) && (final_update ||
            last_progress_time_ - last_on_progress_ >=
                std::chrono::milliseconds(options_.progress_interval_ms));
        if (notify) {
            last_on_progress_ = last_progress_time_;
            checkpoint_locked(true);
        }
    }
    if (notify && listener) listener->on_progress(get_progress_info());
}

bool DownloadTask::update_progress(TaskGeneration generation, Bytes downloaded,
                                   Bytes total, BytesPerSecond speed) {
    std::shared_ptr<IEventListener> listener;
    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation != generation_ || between_attempts_ || status_.load() == TaskStatus::Paused ||
            TaskStateMachine::is_terminal(status_.load())) return false;
        downloaded_bytes_.store(downloaded);
        total_bytes_.store(total);
        current_speed_.store(speed);
        last_progress_time_ = std::chrono::steady_clock::now();
        ++revision_;
        listener = listener_;
        const bool final_update = total > 0 && downloaded >= total;
        notify = (listener || !checkpoint_sink_.expired()) && (final_update ||
            last_progress_time_ - last_on_progress_ >=
                std::chrono::milliseconds(options_.progress_interval_ms));
        if (notify) {
            last_on_progress_ = last_progress_time_;
            checkpoint_locked(true);
        }
    }
    if (!notify || !listener) return true;

    // progress_interval_ms 消费点：on_progress 按任务间隔节流下发。
    // V1 curl 回调与 V2 每 recv 块都直打此咽喉，不节流即事件风暴；
    // 存储值（上方三个 store）始终即时更新，节流只作用于监听回调。
    // 终态进度（downloaded >= total）不节流，监听者必须能看到 100%
    listener->on_progress(get_progress_info());
    return true;
}

void DownloadTask::set_file_info(const FileInfo& info) {
    std::shared_ptr<IEventListener> listener;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        file_info_ = info;
        total_bytes_.store(info.total_size);
        ++revision_;
        listener = listener_;
    }
    if (listener) listener->on_file_info(id_, info);
}

void DownloadTask::set_output_path(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    output_path_ = path;
    ++revision_;
}

bool DownloadTask::set_output_path(TaskGeneration generation, const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (generation != generation_ || between_attempts_ || status_.load() == TaskStatus::Paused ||
        TaskStateMachine::is_terminal(status_.load())) return false;
    output_path_ = path;
    ++revision_;
    return true;
}

void DownloadTask::set_error(const std::string& message) {
    std::shared_ptr<IEventListener> listener;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = message;
        ++revision_;
        checkpoint_locked();
        listener = listener_;
    }
    if (listener) listener->on_error(id_, message);
}

bool DownloadTask::set_error(TaskGeneration generation, const std::string& message) {
    std::shared_ptr<IEventListener> listener;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation != generation_ || between_attempts_ || status_.load() == TaskStatus::Paused ||
            TaskStateMachine::is_terminal(status_.load())) return false;
        error_message_ = message;
        ++revision_;
        checkpoint_locked();
        listener = listener_;
    }
    if (listener) listener->on_error(id_, message);
    return true;
}

bool DownloadTask::apply_pause_if_requested(TaskGeneration generation) {
    TaskStatus old_status;
    std::shared_ptr<IEventListener> listener;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation != generation_ || !pause_requested_.load() ||
            is_finished()) return false;
        old_status = status_.load();
        if (!TaskStateMachine::can_transition(old_status, TaskStatus::Paused)) {
            return false;
        }
        status_.store(TaskStatus::Paused);
        ++revision_;
        checkpoint_locked();
        listener = listener_;
    }
    if (listener) listener->on_status_changed(id_, old_status, TaskStatus::Paused);
    return true;
}

bool DownloadTask::prepare_restart_from_pause() {
    TaskStatus old_status;
    std::shared_ptr<IEventListener> listener;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (status_.load() != TaskStatus::Paused) return false;
        if (!TaskStateMachine::can_transition(status_.load(), TaskStatus::Pending)) {
            return false;
        }
        pause_requested_.store(false);
        old_status = status_.load();
        status_.store(TaskStatus::Pending);
        between_attempts_ = true;
        ++revision_;
        checkpoint_locked();
        listener = listener_;
    }
    if (listener) listener->on_status_changed(id_, old_status, TaskStatus::Pending);
    return true;
}

TaskGeneration DownloadTask::begin_attempt() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (generation_ == std::numeric_limits<TaskGeneration>::max()) {
        throw std::overflow_error("task generation exhausted");
    }
    ++generation_;
    between_attempts_ = false;
    ++revision_;
    error_message_.clear();
    pause_requested_.store(false);
    return generation_;
}

bool DownloadTask::begin_scheduled_attempt(TaskGeneration& generation) {
    std::shared_ptr<IEventListener> listener;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (status_ != TaskStatus::Pending || cancel_requested_ ||
            pause_requested_ || generation_ >= INT64_MAX) return false;
        generation = ++generation_;
        between_attempts_ = false;
        error_message_.clear();
        status_ = TaskStatus::Downloading;
        ++revision_;
        checkpoint_locked();
        listener = listener_;
    }
    if (listener) listener->on_status_changed(id_, TaskStatus::Pending, TaskStatus::Downloading);
    return true;
}

TaskGeneration DownloadTask::generation() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return generation_;
}

void DownloadTask::set_priority(TaskPriority priority) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (priority_.load() != priority) {
        priority_.store(priority);
        ++revision_;
    }
}

bool DownloadTask::set_write_barrier(TaskGeneration generation,
                                     std::shared_ptr<TransferWriteBarrier> barrier) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (generation != generation_) return false;
    if (cancel_requested_.load()) {
        barrier->cancel_and_wait();
    } else if (pause_requested_.load()) {
        barrier->pause_and_wait();
    }
    write_barrier_ = std::move(barrier);
    return true;
}

void DownloadTask::clear_write_barrier(TaskGeneration generation) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (generation == generation_) write_barrier_.reset();
}

void DownloadTask::mark_started() {
    std::lock_guard<std::mutex> lock(mutex_);
    start_time_ = std::chrono::steady_clock::now();
    last_progress_time_ = start_time_;
}

ProgressInfo DownloadTask::get_progress_info() const {
    ProgressInfo info;
    info.task_id = id_;
    info.downloaded_bytes = downloaded_bytes_.load();
    info.total_bytes = total_bytes_.load();
    info.speed = current_speed_.load();
    info.progress = progress();
    info.elapsed = elapsed();
    info.estimated_remaining = estimated_remaining();
    return info;
}

TaskSnapshot DownloadTask::snapshot(const NodeId& node_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return snapshot_locked(node_id);
}

void DownloadTask::bind_checkpoint_sink(const std::shared_ptr<ITaskCheckpointSink>& sink,
                                        const NodeId& node) {
    std::lock_guard<std::mutex> lock(mutex_);
    checkpoint_sink_ = sink;
    checkpoint_node_ = node;
}

void DownloadTask::checkpoint_locked(bool progress_only) const {
    if (auto sink = checkpoint_sink_.lock()) {
        sink->enqueue(snapshot_locked(checkpoint_node_), progress_only);
    }
}

bool DownloadTask::restore_checkpoint(const TaskSnapshot& saved) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (restored_ || generation_ != 0 || status_ != TaskStatus::Pending ||
        saved.key.task_id != id_ || TaskStateMachine::is_terminal(saved.status) ||
        saved.generation >= static_cast<TaskGeneration>(INT64_MAX) ||
        saved.revision >= static_cast<std::uint64_t>(INT64_MAX)) return false;
    restored_ = true;
    generation_ = saved.generation;
    revision_ = saved.revision;
    downloaded_bytes_ = saved.downloaded_bytes;
    total_bytes_ = saved.total_bytes;
    status_ = saved.status == TaskStatus::Paused ? TaskStatus::Paused : TaskStatus::Pending;
    return true;
}

TaskSnapshot DownloadTask::snapshot_locked(const NodeId& node_id) const {
    TaskSnapshot view;
    view.key = TaskKey{node_id, id_};
    view.generation = generation_;
    view.revision = revision_;
    view.url = url_;
    view.status = status_.load();
    view.priority = priority_.load();
    view.downloaded_bytes = downloaded_bytes_.load();
    view.total_bytes = total_bytes_.load();
    view.speed = current_speed_.load();
    view.progress = total_bytes_.load() == 0
        ? 0.0f
        : static_cast<float>(downloaded_bytes_.load()) / static_cast<float>(total_bytes_.load());
    view.output_path = output_path_;
    view.error_message = error_message_;
    view.completed_at_epoch = completed_at_epoch_.load();
    view.seed_info = seed_info_;
    view.peer_counts = peer_counts_;
    view.verification = verification_;
    return view;
}

SeedInfo DownloadTask::get_seed_info() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return seed_info_;
}

void DownloadTask::update_seed_info(const SeedInfo& info) {
    std::lock_guard<std::mutex> lock(mutex_);
    seed_info_ = info;
    ++revision_;
}

PeerCounts DownloadTask::get_peer_counts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return peer_counts_;
}

void DownloadTask::update_peer_counts(const PeerCounts& counts) {
    std::lock_guard<std::mutex> lock(mutex_);
    peer_counts_ = counts;
    ++revision_;
}

std::optional<VerificationInfo> DownloadTask::get_verification() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return verification_;
}

void DownloadTask::update_verification(const VerificationInfo& info) {
    std::lock_guard<std::mutex> lock(mutex_);
    verification_ = info;
    ++revision_;
}

void DownloadTask::clear_verification() {
    std::lock_guard<std::mutex> lock(mutex_);
    verification_.reset();
    ++revision_;
}

}  // namespace falcon
