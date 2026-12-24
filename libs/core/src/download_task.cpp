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
    if (start_time_ == TimePoint{}) {
        return Duration::zero();
    }
    if (is_finished()) {
        return last_progress_time_ - start_time_;
    }
    return std::chrono::steady_clock::now() - start_time_;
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
        handler_->resume(shared_from_this(), listener_);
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
    // DLC-104i: native session cancel only via generation cancel predicate (cancellation_requested_) and
    // drained write barrier; no longer calls legacy handler->cancel.
    if (handler && !dynamic_cast<ITransferSessionProvider*>(handler.get())) {
        handler->cancel(shared_from_this());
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
    listener_ = listener;
}

void DownloadTask::set_status(TaskStatus new_status) {
    (void)set_status(generation(), new_status);
}

bool DownloadTask::set_status(TaskGeneration generation, TaskStatus new_status) {
    TaskStatus old_status;
    IEventListener* listener = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation != generation_) return false;
        old_status = status_.load();
        if (!TaskStateMachine::can_transition(old_status, new_status)) return false;
        status_.store(new_status);
        ++revision_;
        listener = listener_;
    }

    if (new_status == TaskStatus::Completed) {
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        std::int64_t expected = 0;
        completed_at_epoch_.compare_exchange_strong(expected, now);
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
    IEventListener* listener = nullptr;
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
        notify = listener && (final_update ||
            last_progress_time_ - last_on_progress_ >=
                std::chrono::milliseconds(options_.progress_interval_ms));
        if (notify) last_on_progress_ = last_progress_time_;
    }
    if (notify) listener->on_progress(get_progress_info());
}

bool DownloadTask::update_progress(TaskGeneration generation, Bytes downloaded,
                                   Bytes total, BytesPerSecond speed) {
    IEventListener* listener = nullptr;
    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation != generation_ || status_.load() == TaskStatus::Paused ||
            TaskStateMachine::is_terminal(status_.load())) return false;
        downloaded_bytes_.store(downloaded);
        total_bytes_.store(total);
        current_speed_.store(speed);
        last_progress_time_ = std::chrono::steady_clock::now();
        ++revision_;
        listener = listener_;
        const bool final_update = total > 0 && downloaded >= total;
        notify = listener && (final_update ||
            last_progress_time_ - last_on_progress_ >=
                std::chrono::milliseconds(options_.progress_interval_ms));
        if (notify) last_on_progress_ = last_progress_time_;
    }
    if (!notify) return true;

    // progress_interval_ms 消费点：on_progress 按任务间隔节流下发。
    // V1 curl 回调与 V2 每 recv 块都直打此咽喉，不节流即事件风暴；
    // 存储值（上方三个 store）始终即时更新，节流只作用于监听回调。
    // 终态进度（downloaded >= total）不节流，监听者必须能看到 100%
    listener->on_progress(get_progress_info());
    return true;
}

void DownloadTask::set_file_info(const FileInfo& info) {
    std::lock_guard<std::mutex> lock(mutex_);
    file_info_ = info;
    total_bytes_.store(info.total_size);
    ++revision_;

    if (listener_) {
        listener_->on_file_info(id_, info);
    }
}

void DownloadTask::set_output_path(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    output_path_ = path;
    ++revision_;
}

bool DownloadTask::set_output_path(TaskGeneration generation, const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (generation != generation_ || status_.load() == TaskStatus::Paused ||
        TaskStateMachine::is_terminal(status_.load())) return false;
    output_path_ = path;
    ++revision_;
    return true;
}

void DownloadTask::set_error(const std::string& message) {
    IEventListener* listener = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = message;
        ++revision_;
        listener = listener_;
    }
    if (listener) listener->on_error(id_, message);
}

bool DownloadTask::set_error(TaskGeneration generation, const std::string& message) {
    IEventListener* listener = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation != generation_ || status_.load() == TaskStatus::Paused ||
            TaskStateMachine::is_terminal(status_.load())) return false;
        error_message_ = message;
        ++revision_;
        listener = listener_;
    }
    if (listener) listener->on_error(id_, message);
    return true;
}

bool DownloadTask::apply_pause_if_requested(TaskGeneration generation) {
    TaskStatus old_status;
    IEventListener* listener = nullptr;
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
        listener = listener_;
    }
    if (listener) listener->on_status_changed(id_, old_status, TaskStatus::Paused);
    return true;
}

bool DownloadTask::prepare_restart_from_pause() {
    TaskStatus old_status;
    IEventListener* listener = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (status_.load() != TaskStatus::Paused) return false;
        if (!TaskStateMachine::can_transition(status_.load(), TaskStatus::Pending)) {
            return false;
        }
        pause_requested_.store(false);
        old_status = status_.load();
        status_.store(TaskStatus::Pending);
        ++revision_;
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
    ++revision_;
    error_message_.clear();
    pause_requested_.store(false);
    return generation_;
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
}

PeerCounts DownloadTask::get_peer_counts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return peer_counts_;
}

void DownloadTask::update_peer_counts(const PeerCounts& counts) {
    std::lock_guard<std::mutex> lock(mutex_);
    peer_counts_ = counts;
}

std::optional<VerificationInfo> DownloadTask::get_verification() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return verification_;
}

void DownloadTask::update_verification(const VerificationInfo& info) {
    std::lock_guard<std::mutex> lock(mutex_);
    verification_ = info;
}

void DownloadTask::clear_verification() {
    std::lock_guard<std::mutex> lock(mutex_);
    verification_.reset();
    ++revision_;
}

}  // namespace falcon
