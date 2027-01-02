#pragma once

#include <falcon/download_options.hpp>
#include <falcon/bandwidth_budget.hpp>
#include <falcon/data_flow_budget.hpp>
#include <falcon/pending_write_budget.hpp>
#include <falcon/segment_store.hpp>
#include <falcon/task_metrics.hpp>
#include <falcon/download_output.hpp>
#include <falcon/types.hpp>
#include <falcon/detail/injection.hpp>

#include <cstdint>
#include <chrono>
#include <functional>
#include <mutex>
#include <deque>
#include <condition_variable>
#include <optional>
#include <string>
#include <utility>
#include <thread>

namespace falcon {

/// Immutable-by-convention input copied when a task execution attempt starts.
/// Protocol code receives no DownloadTask pointer and cannot mutate task state.
struct TransferSessionParameters {
    TaskKey task;
    TaskGeneration generation = 0;
    std::string url;
    std::string output_path;
    /// Metadata attached by an upstream planner (for example a Metalink hash).
    /// Protocol sessions may refine it and publish the result through FileInfo.
    FileInfo file_info;
    DownloadOptions options;
    BytesPerSecond rate_limit = 0;
    std::uint32_t max_connections = 1;
    std::uint32_t flow_weight = 2;
    /// Re-read the current engine/task limit while a native session is active.
    std::function<BytesPerSecond()> rate_limit_provider;
    /// TaskManager pause state is exposed separately from the combined stop
    /// predicate so protocols with persistent checkpoints can preserve them
    /// on pause and retire them on cancellation.
    std::function<bool()> pause_requested_provider;
    /// Live stop-seeding request flag from the real task.  Handlers that
    /// observe `DownloadTask::stop_seeding_requested()` on a shadow task
    /// need this forwarded — the RPC entry point only sets it on the real
    /// task instance.
    std::function<bool()> stop_seeding_requested_provider;
    Bytes max_buffered_bytes = 0;
    /// Per-engine output factory injected by TaskManager (DLC-106d).
    DownloadOutputFactory output_factory;
    /// Per-engine source provider injected by TaskManager (content sha256 -> URLs).
    std::function<std::vector<std::string>(const std::string&)> pull_source_provider;
    SegmentBitmapStore segment_bitmap_store;
    std::shared_ptr<DataFlowBudget> flow_budget;
    std::shared_ptr<PendingWriteBudget> write_buffer_budget;
    std::shared_ptr<BandwidthBudget> bandwidth_budget;
};

[[nodiscard]] inline BytesPerSecond current_rate_limit(
    const TransferSessionParameters& parameters) {
    return parameters.rate_limit_provider ? parameters.rate_limit_provider()
                                         : parameters.rate_limit;
}

enum class TransferEventKind : std::uint8_t {
    Preparing, Progress, FileInfo, OutputReady, Telemetry, Verification, Completed, Failed,
    Paused, Cancelled
};

/// Events carry absolute counters, so consumers never add repeated byte totals.
struct TransferEvent {
    TaskKey task;
    TaskGeneration generation = 0;
    std::uint64_t sequence = 0;
    TransferEventKind kind = TransferEventKind::Progress;
    Bytes downloaded = 0;
    Bytes total = 0;
    BytesPerSecond speed = 0;
    std::string value; // path, error, or protocol-neutral detail
    std::optional<FileInfo> file_info;
    std::optional<SeedInfo> seed_info;
    std::optional<PeerCounts> peer_counts;
    std::optional<VerificationInfo> verification_info;
};

/// The sole path from a protocol session back to task/application state.
class TransferEventSink {
public:
    virtual ~TransferEventSink() = default;  // GCOVR_EXCL_LINE
    /// Returns false for duplicate/out-of-order events or events after terminal.
    virtual bool publish(const TransferEvent& event) = 0;
};

/// Serializes event delivery and enforces exactly-once sequence/terminal rules.
/// Implementations should forward accepted events after releasing their own locks.
class TransferEventGate final : public TransferEventSink {
public:
    using Forward = std::function<void(const TransferEvent&)>;
    using Accept = std::function<bool(const TransferEvent&)>;

    TransferEventGate(TaskKey task, TaskGeneration generation, Forward forward,
                      Accept accept = {})
        : task_(std::move(task)), generation_(generation), forward_(std::move(forward)),
          accept_(std::move(accept)) {}

    bool publish(const TransferEvent& event) override {
        bool drain = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (event.task != task_ || event.generation != generation_ ||
                event.sequence <= last_sequence_ || terminal_ ||
                (accept_ && !accept_(event))) return false;
            if (event.kind == TransferEventKind::Progress && event.downloaded < last_downloaded_) {
                return false;
            }
            if (event.kind == TransferEventKind::Progress && has_progress_ &&
                event.downloaded == last_downloaded_ && event.total == last_total_ &&
                event.speed == last_speed_) return false;
            last_sequence_ = event.sequence;
            if (event.kind == TransferEventKind::Progress) {
                last_downloaded_ = event.downloaded;
                last_total_ = event.total;
                last_speed_ = event.speed;
                has_progress_ = true;
            }
            terminal_ = event.kind == TransferEventKind::Completed ||
                        event.kind == TransferEventKind::Failed ||
                        event.kind == TransferEventKind::Cancelled;
            pending_.push_back(event);
            if (!dispatching_) {
                dispatching_ = true;
                drain = true;
            }
        }
        if (!drain) return true;

        for (;;) {
            TransferEvent next;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (pending_.empty()) {
                    dispatching_ = false;
                    break;
                }
                next = std::move(pending_.front());
                pending_.pop_front();
            }
            if (accept_ && !accept_(next)) {
                std::lock_guard<std::mutex> lock(mutex_);
                const bool is_terminal = next.kind == TransferEventKind::Completed ||
                                         next.kind == TransferEventKind::Failed ||
                                         next.kind == TransferEventKind::Cancelled;
                if (is_terminal && terminal_ && last_sequence_ == next.sequence) {
                    terminal_ = false;
                }
                continue;
            }
            try {
                if (forward_) forward_(next);
            } catch (...) {
                std::lock_guard<std::mutex> lock(mutex_);
                dispatching_ = false;
                throw;
            }
        }
        return true;
    }

private:
    std::mutex mutex_;
    TaskKey task_;
    TaskGeneration generation_;
    Forward forward_;
    Accept accept_;
    std::deque<TransferEvent> pending_;
    bool dispatching_ = false;
    std::uint64_t last_sequence_ = 0;
    Bytes last_downloaded_ = 0;
    Bytes last_total_ = 0;
    BytesPerSecond last_speed_ = 0;
    bool has_progress_ = false;
    bool terminal_ = false;
};

/// Write barrier owned by one transfer attempt. pause_and_wait() closes the
/// gate before waiting for writes already inside their commit callback. Once it
/// returns, no later write callback can start; resumed attempts receive a new barrier.
class TransferWriteBarrier final {
public:
    bool write(const std::function<void()>& commit) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (closed_ || cancelled_) return false;
            ++active_writes_;
        }

        try {
            if (detail::inject_failure(detail::InjectPoint::TransferWriteDelay)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            if (commit) commit();
        } catch (...) {
            finish_write();
            throw;
        }
        finish_write();
        return true;
    }

    void close_for_pause() {
        std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
    }

    bool publishing() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return active_writes_ != 0;
    }

    void pause_and_wait() {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!cancelled_) closed_ = true;
        drained_.wait(lock, [this] { return active_writes_ == 0; });
    }

    void cancel_and_wait() {
        std::unique_lock<std::mutex> lock(mutex_);
        cancelled_ = true;
        closed_ = true;
        drained_.wait(lock, [this] { return active_writes_ == 0; });
    }

    [[nodiscard]] bool closed() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return closed_ || cancelled_;
    }

    /// True once cancel_and_wait() has claimed this barrier and no write
    /// is in flight: the drain finished, so the cancel owns the attempt's
    /// outcome. A terminal event a drained session emits afterwards must
    /// be rejected by the event gate; events emitted while a write is
    /// still inside the barrier are that publication finishing and pass
    /// through (the cancel is waiting for exactly those) (DLC-103f).
    [[nodiscard]] bool cancelled_and_drained() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return cancelled_ && active_writes_ == 0;
    }

private:
    void finish_write() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (--active_writes_ == 0) drained_.notify_all();
    }

    mutable std::mutex mutex_;
    std::condition_variable drained_;
    std::size_t active_writes_ = 0;
    bool closed_ = false;
    bool cancelled_ = false;
};

/// Session-side event writer. Identity and monotonically increasing sequence
/// are assigned centrally so protocol implementations cannot double-count by
/// reusing or forgetting event numbers.
class TransferEventEmitter final {
public:
    TransferEventEmitter(TaskKey task, TaskGeneration generation, TransferEventSink& sink)
        : task_(std::move(task)), generation_(generation), sink_(sink) {}

    // Qt defines emit as an empty macro. Preserve it for the including file.
#pragma push_macro("emit")
#undef emit
    bool emit(TransferEventKind kind, Bytes downloaded = 0, Bytes total = 0,
              BytesPerSecond speed = 0, std::string value = {},
              std::optional<FileInfo> info = std::nullopt,
              std::optional<SeedInfo> seed_info = std::nullopt,
              std::optional<PeerCounts> peer_counts = std::nullopt,
              std::optional<VerificationInfo> verification_info = std::nullopt) {
        std::lock_guard<std::mutex> lock(mutex_);
        TransferEvent event{task_, generation_, ++next_sequence_,
                            kind, downloaded, total, speed, std::move(value),
                            std::move(info), std::move(seed_info),
                            std::move(peer_counts),
                            std::move(verification_info)};
        return sink_.publish(event);
    }
#pragma pop_macro("emit")

private:
    TaskKey task_;
    TaskGeneration generation_;
    TransferEventSink& sink_;
    std::mutex mutex_;
    std::uint64_t next_sequence_ = 0;
};

/// A protocol execution bound to one attempt and an event sink.
class TransferSession {
public:
    struct Capabilities {
        /// The backend individually leases each active payload flow.
        bool per_flow_budget = false;
        /// The backend can enforce one limit for its whole task/session.
        bool session_rate_limit = false;
        /// The backend can pause reads against the shared pending-write budget.
        bool pending_write_backpressure = false;
    };

    virtual ~TransferSession() = default;  // GCOVR_EXCL_LINE
    [[nodiscard]] virtual const TransferSessionParameters& parameters() const noexcept = 0;
    [[nodiscard]] virtual Capabilities capabilities() const noexcept { return {}; }
    virtual void run(TransferEventEmitter& events, TransferWriteBarrier& writes,
                     const std::function<bool()>& cancelled) = 0;
};

} // namespace falcon
