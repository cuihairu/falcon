#pragma once

// Test-only support header (lives in libs/core/tests/support, never installed).

// Shared test harness bridge: wraps a legacy IProtocolHandler (download/
// pause/resume/cancel callbacks) in the TransferSession contract TaskManager
// now requires.  Production code never includes this header — it exists so
// test-only handlers in apps/*/tests and libs/*/tests can migrate to the
// provider seam with one mixin and one method.
//
// The shadow task keeps the legacy semantics: the listener maps status
// changes to TransferEvents, and the control thread turns the combined
// stop predicate (cancel OR pause OR write-barrier close) into the
// legacy cancel()/pause() calls — pause is checked first because the
// TaskManager predicate includes pause_requested.

#include "falcon/event_listener.hpp"
#include "falcon/protocol_handler.hpp"
#include "falcon/transfer_session.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <thread>
#include <utility>

namespace falcon::test {

class LegacyTestSessionListener final : public IEventListener {
public:
    LegacyTestSessionListener(TransferEventEmitter& events,
                              DownloadTask::Ptr task,
                              std::shared_ptr<TransferSessionParameters>
                                  parameters = {})
        : events_(events), task_(std::move(task)),
          parameters_(std::move(parameters)) {}

    void on_status_changed(TaskId, TaskStatus, TaskStatus next) override {
        switch (next) {
        case TaskStatus::Preparing:
            events_.emit(TransferEventKind::Preparing);
            break;
        case TaskStatus::Downloading:
            events_.emit(TransferEventKind::Preparing);
            break;
        case TaskStatus::Paused:
            // Flush snapshots before Paused: pause is not terminal, but the
            // window between pause and resume must still expose the last
            // seed/peer/verification state the handler published.
            flush_snapshots();
            events_.emit(TransferEventKind::Paused, task_->downloaded_bytes(),
                         task_->total_bytes());
            break;
        case TaskStatus::Cancelled:
            flush_snapshots();
            events_.emit(TransferEventKind::Cancelled, task_->downloaded_bytes(),
                         task_->total_bytes());
            break;
        case TaskStatus::Failed:
            flush_snapshots();
            events_.emit(TransferEventKind::Failed, task_->downloaded_bytes(),
                         task_->total_bytes(), 0, task_->error_message());
            break;
        case TaskStatus::Completed:
            // The event gate closes on Completed — snapshots published
            // directly on the shadow task must cross first or the final
            // seed/verification state is lost.
            flush_snapshots();
            events_.emit(TransferEventKind::OutputReady,
                         task_->downloaded_bytes(), task_->total_bytes(), 0,
                         task_->output_path());
            events_.emit(TransferEventKind::Completed, task_->downloaded_bytes(),
                         task_->total_bytes());
            break;
        case TaskStatus::Pending:
            break;
        }
    }

    void on_progress(const ProgressInfo& info) override {
        events_.emit(TransferEventKind::Progress, info.downloaded_bytes,
                     info.total_bytes, info.speed);
    }

    void on_error(TaskId, const std::string& message) override {
        events_.emit(TransferEventKind::Failed, task_->downloaded_bytes(),
                     task_->total_bytes(), 0, message);
    }

    void on_file_info(TaskId, const FileInfo& info) override {
        events_.emit(TransferEventKind::FileInfo, task_->downloaded_bytes(),
                     info.total_size, 0, {}, info);
    }

    // Runtime limit/budget queries: TaskManager pushes the live engine
    // values into the session parameters, so handlers that hot-apply speed
    // limits must see them through the shadow listener (the default
    // implementations would return 0 / an empty context).
    [[nodiscard]] BytesPerSecond query_speed_limit(TaskId) override {
        if (!parameters_) return 0;
        return current_rate_limit(*parameters_);
    }

    [[nodiscard]] TransferBudgetContext query_transfer_budgets(TaskId) override {
        TransferBudgetContext context;
        if (!parameters_) return context;
        context.task_key = parameters_->task.node_id + ":" +
                           std::to_string(parameters_->task.task_id);
        context.flow_weight = parameters_->flow_weight;
        context.flow_budget = parameters_->flow_budget;
        context.pending_write_budget = parameters_->write_buffer_budget;
        context.bandwidth_budget = parameters_->bandwidth_budget;
        return context;
    }

    /// Forward seed/peer/verification snapshots the handler published
    /// directly on the shadow task.  Safe to call repeatedly — TaskManager
    /// applies each field idempotently.
    void flush_snapshots() {
        const auto seed = task_->get_seed_info();
        const auto peers = task_->get_peer_counts();
        const auto verification = task_->get_verification();
        if (seed.uploaded_bytes || seed.downloaded_bytes ||
            seed.seeding_active || !seed.stop_reason.empty()) {
            events_.emit(TransferEventKind::Telemetry, task_->downloaded_bytes(),
                         task_->total_bytes(), 0, {}, std::nullopt, seed);
        }
        if (peers.seeders || peers.connections || peers.dht || peers.tracker ||
            peers.pex) {
            events_.emit(TransferEventKind::Telemetry, task_->downloaded_bytes(),
                         task_->total_bytes(), 0, {}, std::nullopt, std::nullopt,
                         peers);
        }
        if (verification) {
            events_.emit(TransferEventKind::Verification,
                         task_->downloaded_bytes(), task_->total_bytes(), 0, {},
                         std::nullopt, std::nullopt, std::nullopt, verification);
        }
    }

private:
    TransferEventEmitter& events_;
    DownloadTask::Ptr task_;
    std::shared_ptr<TransferSessionParameters> parameters_;
};

class LegacyTestSession final : public TransferSession {
public:
    LegacyTestSession(IProtocolHandler& handler,
                      TransferSessionParameters parameters)
        : handler_(handler), parameters_(std::move(parameters)) {}

    const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier&,
             const std::function<bool()>& cancelled) override {
        if (cancelled()) return;
        auto task = std::make_shared<DownloadTask>(
            parameters_.task.task_id, parameters_.url, parameters_.options);
        task->set_output_path(parameters_.output_path);
        auto shared_parameters =
            std::make_shared<TransferSessionParameters>(parameters_);
        LegacyTestSessionListener listener(events, task, shared_parameters);
        task->set_listener(&listener);
        std::atomic<bool> finished{false};
        std::atomic<bool> pause_sent{false};
        std::atomic<bool> cancel_sent{false};
        // Handlers may publish seed/peer/verification snapshots directly on
        // the shadow task at any time; forward them while running so
        // long-lived monitoring windows stay observable on the real task.
        std::thread snapshot_forwarder([&] {
            while (!finished.load(std::memory_order_acquire)) {
                listener.flush_snapshots();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        std::thread control([&] {
            while (!finished.load(std::memory_order_acquire)) {
                // Stop-seeding requests only land on the real task (the RPC
                // entry point sets the flag there); forward them onto the
                // shadow task so legacy handlers polling
                // stop_seeding_requested() observe the manual stop.
                if (parameters_.stop_seeding_requested_provider &&
                    parameters_.stop_seeding_requested_provider() &&
                    !task->stop_seeding_requested()) {
                    task->request_stop_seeding();
                }
                // The combined stop predicate includes pause_requested, so
                // pause MUST be checked before cancellation — otherwise a
                // pause is misread as a cancel and the shadow task emits a
                // Cancelled event that overwrites the real task's Paused
                // status (resume then fails).
                if (parameters_.pause_requested_provider &&
                    parameters_.pause_requested_provider()) {
                    if (!pause_sent.exchange(true)) handler_.pause(task);
                } else if (cancelled() && !cancel_sent.exchange(true)) {
                    handler_.cancel(task);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        try {
            handler_.download(task, &listener);
        } catch (...) {
            finished.store(true, std::memory_order_release);
            control.join();
            snapshot_forwarder.join();
            task->set_listener(nullptr);
            throw;
        }
        // Final flush while the gate is still open (the listener already
        // flushed before any terminal status event the handler emitted).
        listener.flush_snapshots();
        finished.store(true, std::memory_order_release);
        control.join();
        snapshot_forwarder.join();
        task->set_listener(nullptr);
        if (cancelled() && task->status() == TaskStatus::Downloading) {
            events.emit(TransferEventKind::Cancelled, task->downloaded_bytes(),
                        task->total_bytes());
        }
    }

private:
    IProtocolHandler& handler_;
    TransferSessionParameters parameters_;
};

inline std::unique_ptr<TransferSession> make_legacy_test_session(
    IProtocolHandler& handler, const TransferSessionParameters& parameters) {
    return std::make_unique<LegacyTestSession>(handler, parameters);
}

/// Mixin for test protocol handlers: adds the ITransferSessionProvider seam
/// by wrapping the handler's ordinary download() path in LegacyTestSession.
template <typename Handler>
class LegacyTestHandlerMixin : public ITransferSessionProvider {
public:
    [[nodiscard]] std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override {
        return make_legacy_test_session(static_cast<Handler&>(*this),
                                        parameters);
    }
};

}  // namespace falcon::test
