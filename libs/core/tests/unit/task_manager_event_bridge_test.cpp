/**
 * @file task_manager_event_bridge_test.cpp
 * @brief ARCH-023: event-facing decomposition of TaskManager::Impl
 */

#include <gtest/gtest.h>
#include <falcon/download_task.hpp>
#include <falcon/event_dispatcher.hpp>

#include "task_manager_event_bridge.hpp"
#include "task_manager_listener_registry.hpp"

#include <mutex>
#include <string>
#include <unordered_set>

namespace {

struct RecordingListener : public falcon::IEventListener {
    std::mutex mutex;
    int status_changes = 0;
    int completions = 0;
    int progress = 0;
    int errors = 0;
    int file_infos = 0;
    std::string last_error;

    void on_status_changed(falcon::TaskId, falcon::TaskStatus,
                           falcon::TaskStatus) override {
        std::lock_guard<std::mutex> lock(mutex);
        ++status_changes;
    }
    void on_completed(falcon::TaskId, const std::string&) override {
        std::lock_guard<std::mutex> lock(mutex);
        ++completions;
    }
    void on_progress(const falcon::ProgressInfo&) override {
        std::lock_guard<std::mutex> lock(mutex);
        ++progress;
    }
    void on_error(falcon::TaskId, const std::string& message) override {
        std::lock_guard<std::mutex> lock(mutex);
        ++errors;
        last_error = message;
    }
    void on_file_info(falcon::TaskId, const falcon::FileInfo&) override {
        std::lock_guard<std::mutex> lock(mutex);
        ++file_infos;
    }
};

falcon::DownloadTask::Ptr make_task(falcon::TaskId id) {
    falcon::DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "bridge.bin";
    return std::make_shared<falcon::DownloadTask>(id, "https://example.com/bridge.bin", options);
}

} // namespace

TEST(TaskManagerEventBridgeTest, ActiveSetTracksStatusTransitionsAndDispatchesCompletion) {
    falcon::EventDispatcherConfig cfg;
    cfg.enable_async_dispatch = false;
    falcon::EventDispatcher dispatcher(cfg);
    RecordingListener listener;
    dispatcher.add_listener(&listener);

    std::mutex active_mutex;
    std::unordered_set<falcon::TaskId> active_tasks;
    auto task = make_task(17);
    falcon::detail::TaskManagerEventBridge bridge(
        &dispatcher, active_tasks, active_mutex,
        [&](falcon::TaskId id) { return id == 17 ? task : nullptr; });

    using S = falcon::TaskStatus;
    bridge.on_status_changed(17, S::Pending, S::Preparing);
    EXPECT_EQ(active_tasks.count(17), 1u);
    bridge.on_status_changed(17, S::Preparing, S::Downloading);
    EXPECT_EQ(active_tasks.count(17), 1u);
    EXPECT_EQ(listener.completions, 0);

    bridge.on_status_changed(17, S::Downloading, S::Completed);
    EXPECT_EQ(active_tasks.count(17), 0u);
    EXPECT_EQ(listener.status_changes, 3);
    EXPECT_EQ(listener.completions, 1);

    bridge.on_status_changed(17, S::Completed, S::Completed);
    // Repeated terminal status still dispatches status_changed, but must not
    // re-enter the active set or emit a second completion event.
    EXPECT_EQ(active_tasks.count(17), 0u);
    EXPECT_EQ(listener.status_changes, 4);
    EXPECT_EQ(listener.completions, 1);
    dispatcher.remove_listener(&listener);
}

TEST(TaskManagerEventBridgeTest, CompletedEventIsSkippedForRemovedOrSupersededTask) {
    falcon::EventDispatcherConfig cfg;
    cfg.enable_async_dispatch = false;
    falcon::EventDispatcher dispatcher(cfg);
    RecordingListener listener;
    dispatcher.add_listener(&listener);

    std::mutex active_mutex;
    std::unordered_set<falcon::TaskId> active_tasks;
    // Owner's lookup no longer resolves the task (removed / newer generation).
    falcon::detail::TaskManagerEventBridge bridge(
        &dispatcher, active_tasks, active_mutex,
        [](falcon::TaskId) { return falcon::DownloadTask::Ptr{}; });

    bridge.on_status_changed(42, falcon::TaskStatus::Downloading,
                             falcon::TaskStatus::Completed);
    EXPECT_EQ(active_tasks.count(42), 0u);
    EXPECT_EQ(listener.status_changes, 1);
    EXPECT_EQ(listener.completions, 0);
    dispatcher.remove_listener(&listener);
}

TEST(TaskManagerEventBridgeTest, ForwardsProgressErrorAndFileInfoOnlyWhileDispatcherAttached) {
    std::mutex active_mutex;
    std::unordered_set<falcon::TaskId> active_tasks;
    falcon::detail::TaskManagerEventBridge bridge(
        nullptr, active_tasks, active_mutex,
        [](falcon::TaskId) { return falcon::DownloadTask::Ptr{}; });

    falcon::ProgressInfo info;
    info.task_id = 9;
    bridge.on_progress(info);
    bridge.on_error(9, "no dispatcher");
    bridge.on_file_info(9, falcon::FileInfo{});

    falcon::EventDispatcherConfig cfg;
    cfg.enable_async_dispatch = false;
    falcon::EventDispatcher dispatcher(cfg);
    RecordingListener listener;
    dispatcher.add_listener(&listener);
    bridge.set_dispatcher(&dispatcher);

    bridge.on_progress(info);
    bridge.on_error(9, "bridge error");
    bridge.on_file_info(9, falcon::FileInfo{});
    EXPECT_EQ(listener.progress, 1);
    EXPECT_EQ(listener.errors, 1);
    EXPECT_EQ(listener.last_error, "bridge error");
    EXPECT_EQ(listener.file_infos, 1);

    bridge.set_dispatcher(nullptr);
    bridge.on_error(9, "detached");
    EXPECT_EQ(listener.errors, 1);
    dispatcher.remove_listener(&listener);
}

TEST(TaskListenerRegistryTest, DetachWaitsForCallbackAlreadyInFlight) {
    struct Blocking final : RecordingListener {
        std::promise<void> entered, release;
        void on_error(falcon::TaskId, const std::string&) override {
            entered.set_value();
            release.get_future().wait_for(std::chrono::seconds(3));
        }
    } listener;
    falcon::detail::TaskListenerRegistry registry;
    auto task = make_task(22);
    registry.attach(&listener, task);
    auto notify = std::async(std::launch::async, [&] { task->set_error("error"); });
    ASSERT_EQ(listener.entered.get_future().wait_for(std::chrono::seconds(2)), std::future_status::ready);
    auto detach = std::async(std::launch::async, [&] { registry.detach_all(); });
    EXPECT_EQ(detach.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    listener.release.set_value();
    notify.get();
    detach.get();
}

TEST(TaskListenerRegistryTest, DetachAllPreventsLateCallbacksAndTracksWeakTasks) {
    falcon::detail::TaskListenerRegistry registry;
    RecordingListener listener;
    auto task = make_task(21);
    registry.attach(&listener, task);
    EXPECT_EQ(registry.tracked_count(), 1u);

    task->set_status(falcon::TaskStatus::Preparing);
    EXPECT_EQ(listener.status_changes, 1);

    {
        // An expired weak entry must not block or crash detach_all.
        auto expired = make_task(22);
        registry.attach(&listener, expired);
    }
    EXPECT_EQ(registry.tracked_count(), 2u);

    registry.detach_all();
    EXPECT_EQ(registry.tracked_count(), 0u);
    task->set_status(falcon::TaskStatus::Downloading);
    EXPECT_EQ(listener.status_changes, 1);
}
