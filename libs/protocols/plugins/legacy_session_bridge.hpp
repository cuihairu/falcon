#pragma once

#include <falcon/exceptions.hpp>
#include <falcon/protocol_handler.hpp>

#include <memory>
#include <atomic>
#include <chrono>
#include <thread>

namespace falcon::protocols::detail {

/// Runs a provider session for a compatibility shadow task.
///
/// Wrapper protocols still expose the legacy handler API to their callers,
/// but their delegated payload must use the same TransferSession contract as
/// a TaskManager scheduled task. The shadow task remains the compatibility
/// state holder for pause/cancel and legacy listeners.
class LegacySessionEventSink final : public TransferEventSink {
public:
    explicit LegacySessionEventSink(const DownloadTask::Ptr& task)
        : task_(task) {}

    bool publish(const TransferEvent& event) override {
        switch (event.kind) {
        case TransferEventKind::Preparing:
            task_->set_status(TaskStatus::Preparing);
            break;
        case TransferEventKind::Progress:
            task_->update_progress(event.downloaded, event.total, event.speed);
            break;
        case TransferEventKind::FileInfo:
            if (event.file_info) task_->set_file_info(*event.file_info);
            break;
        case TransferEventKind::OutputReady:
            if (!event.value.empty()) task_->set_output_path(event.value);
            break;
        case TransferEventKind::Completed:
            task_->set_status(TaskStatus::Completed);
            break;
        case TransferEventKind::Failed:
            task_->set_error(event.value);
            task_->set_status(TaskStatus::Failed);
            break;
        case TransferEventKind::Paused:
            task_->set_status(TaskStatus::Paused);
            break;
        case TransferEventKind::Cancelled:
            task_->set_status(TaskStatus::Cancelled);
            break;
        case TransferEventKind::Telemetry:
        case TransferEventKind::Verification:
            break;
        }
        return true;
    }

private:
    DownloadTask::Ptr task_;
};

inline void run_legacy_session(IProtocolHandler* target,
                               const DownloadTask::Ptr& task) {
    auto* provider = dynamic_cast<ITransferSessionProvider*>(target);
    if (!provider) {
        throw UnsupportedProtocolException(
            "delegated target has no TransferSession provider");
    }

    TransferSessionParameters parameters;
    parameters.task = TaskKey{"", task->id()};
    parameters.url = task->url();
    parameters.output_path = task->output_path();
    parameters.options = task->options();

    auto session = provider->create_session(parameters);
    if (!session) {
        throw UnsupportedProtocolException(
            "delegated target declined TransferSession execution");
    }

    LegacySessionEventSink sink(task);
    TransferEventEmitter events(parameters.task, parameters.generation, sink);
    TransferWriteBarrier writes;
    session->run(events, writes, [&task] {
        return task->status() == TaskStatus::Paused ||
               task->status() == TaskStatus::Cancelled;
    });
}

class LegacyProviderSessionListener final : public IEventListener {
public:
    LegacyProviderSessionListener(TransferEventEmitter& events,
                                  const DownloadTask::Ptr& task)
        : events_(events), task_(task) {}

    void on_status_changed(TaskId, TaskStatus, TaskStatus next) override {
        switch (next) {
        case TaskStatus::Preparing:
            events_.emit(TransferEventKind::Preparing);
            break;
        case TaskStatus::Downloading:
            events_.emit(TransferEventKind::Preparing);
            break;
        case TaskStatus::Paused:
            events_.emit(TransferEventKind::Paused, task_->downloaded_bytes(),
                         task_->total_bytes());
            break;
        case TaskStatus::Cancelled:
            events_.emit(TransferEventKind::Cancelled, task_->downloaded_bytes(),
                         task_->total_bytes());
            break;
        case TaskStatus::Failed:
            events_.emit(TransferEventKind::Failed, task_->downloaded_bytes(),
                         task_->total_bytes(), 0, task_->error_message());
            break;
        case TaskStatus::Completed:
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

private:
    TransferEventEmitter& events_;
    DownloadTask::Ptr task_;
};

class LegacyProviderTransferSession final : public TransferSession {
public:
    LegacyProviderTransferSession(IProtocolHandler& handler,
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
        LegacyProviderSessionListener listener(events, task);
        task->set_listener(&listener);

        std::atomic<bool> finished{false};
        std::thread control([&] {
            while (!finished.load(std::memory_order_acquire)) {
                if (cancelled()) {
                    task->set_status(TaskStatus::Cancelled);
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        try {
            handler_.download(task, &listener);
        } catch (...) {
            finished.store(true, std::memory_order_release);
            control.join();
            throw;
        }
        finished.store(true, std::memory_order_release);
        control.join();
    }

private:
    IProtocolHandler& handler_;
    TransferSessionParameters parameters_;
};

inline std::unique_ptr<TransferSession> make_legacy_provider_session(
    IProtocolHandler& handler, const TransferSessionParameters& parameters) {
    return std::make_unique<LegacyProviderTransferSession>(handler, parameters);
}

} // namespace falcon::protocols::detail
