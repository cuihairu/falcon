#pragma once

#include <falcon/protocol_handler.hpp>

#include <memory>
#include <atomic>
#include <chrono>
#include <thread>

namespace falcon::test {

class LegacyTestSessionListener final : public IEventListener {
public:
    LegacyTestSessionListener(TransferEventEmitter& events,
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
        LegacyTestSessionListener listener(events, task);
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

} // namespace falcon::test
