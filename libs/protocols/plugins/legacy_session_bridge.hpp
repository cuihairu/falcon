#pragma once

#include <falcon/exceptions.hpp>
#include <falcon/protocol_handler.hpp>

#include <memory>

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

} // namespace falcon::protocols::detail
