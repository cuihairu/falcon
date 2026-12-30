// Falcon Event Dispatcher Unit Tests

#include <falcon/event_dispatcher.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <stdexcept>

namespace {

class CountingListener final : public falcon::IEventListener {
public:
    void on_status_changed(falcon::TaskId, falcon::TaskStatus, falcon::TaskStatus) override {
        status_changed.fetch_add(1);
        notify();
    }

    void on_progress(const falcon::ProgressInfo&) override {
        progress.fetch_add(1);
        notify();
    }

    void on_error(falcon::TaskId, const std::string&) override {
        errors.fetch_add(1);
        notify();
    }

    void on_completed(falcon::TaskId, const std::string&) override {
        completed.fetch_add(1);
        notify();
    }

    bool wait_for_total(int expected, std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mu);
        return cv.wait_for(lock, timeout, [&] { return total() >= expected; });
    }

    int total() const {
        return status_changed.load() + progress.load() + errors.load() + completed.load();
    }

    std::atomic<int> status_changed{0};
    std::atomic<int> progress{0};
    std::atomic<int> errors{0};
    std::atomic<int> completed{0};

private:
    void notify() {
        std::lock_guard<std::mutex> lock(mu);
        cv.notify_all();
    }

    mutable std::mutex mu;
    std::condition_variable cv;
};

// For the queue-full test: block the worker thread so the queue cannot drain,
// making the drop count independent of scheduler speed (on macOS runners the
// worker could drain all 100 dispatches, leaving dropped == 0 and flaking).
class BlockingProgressListener final : public falcon::IEventListener {
public:
    void on_status_changed(falcon::TaskId, falcon::TaskStatus, falcon::TaskStatus) override {}
    void on_progress(const falcon::ProgressInfo&) override {
        {
            std::lock_guard<std::mutex> lock(mu);
            entered = true;
        }
        cv.notify_all();
        std::unique_lock<std::mutex> lock(mu);
        cv.wait(lock, [this] { return released; });
    }
    void on_error(falcon::TaskId, const std::string&) override {}
    void on_completed(falcon::TaskId, const std::string&) override {}

    bool wait_until_entered(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mu);
        return cv.wait_for(lock, timeout, [this] { return entered; });
    }

    void release() {
        {
            std::lock_guard<std::mutex> lock(mu);
            released = true;
        }
        cv.notify_all();
    }

private:
    std::mutex mu;
    std::condition_variable cv;
    bool entered = false;
    bool released = false;
};

} // namespace

TEST(EventDispatcherTest, DispatchSyncDoesNotQueue) {
    falcon::EventDispatcherConfig config;
    config.enable_async_dispatch = false;

    falcon::EventDispatcher dispatcher(config);
    CountingListener listener;
    dispatcher.add_listener(&listener);
    dispatcher.start();

    dispatcher.dispatch_status_changed(1, falcon::TaskStatus::Pending, falcon::TaskStatus::Downloading);
    EXPECT_TRUE(listener.wait_for_total(1, std::chrono::milliseconds(250)));

    EXPECT_EQ(dispatcher.get_queue_size(), 0u);
    EXPECT_EQ(dispatcher.get_dropped_count(), 0u);
    EXPECT_GE(dispatcher.get_processed_count(), 1u);
}

TEST(EventDispatcherTest, DropWhenNotRunning) {
    falcon::EventDispatcherConfig config;
    config.enable_async_dispatch = true;
    config.max_queue_size = 1;

    falcon::EventDispatcher dispatcher(config);
    CountingListener listener;
    dispatcher.add_listener(&listener);

    EXPECT_TRUE(dispatcher.dispatch(std::make_shared<falcon::StatusChangedEvent>(
        1, falcon::TaskStatus::Pending, falcon::TaskStatus::Preparing)));
    EXPECT_FALSE(dispatcher.dispatch(std::make_shared<falcon::StatusChangedEvent>(
        2, falcon::TaskStatus::Pending, falcon::TaskStatus::Preparing)));

    EXPECT_EQ(dispatcher.get_queue_size(), 1u);
    EXPECT_EQ(dispatcher.get_dropped_count(), 1u);
    EXPECT_EQ(listener.total(), 0);
}

TEST(EventDispatcherTest, AsyncDispatchDeliversEvents) {
    falcon::EventDispatcherConfig config;
    config.enable_async_dispatch = true;
    config.thread_pool_size = 1;

    falcon::EventDispatcher dispatcher(config);
    CountingListener listener;
    dispatcher.add_listener(&listener);
    dispatcher.start();

    falcon::ProgressInfo info;
    info.task_id = 7;
    info.downloaded_bytes = 1;
    info.total_bytes = 2;
    info.speed = 1;
    info.progress = 0.5f;

    dispatcher.dispatch_progress(7, info);
    dispatcher.dispatch_completed(7, "out.bin", 2, falcon::Duration{0});

    EXPECT_TRUE(listener.wait_for_total(2, std::chrono::milliseconds(500)));
    dispatcher.stop(true);

    EXPECT_EQ(dispatcher.get_dropped_count(), 0u);
    EXPECT_GE(dispatcher.get_processed_count(), 2u);
}

// Added: multi-threaded concurrent event dispatch test
TEST(EventDispatcherTest, ConcurrentDispatch) {
    falcon::EventDispatcherConfig config;
    config.enable_async_dispatch = true;
    config.thread_pool_size = 4;
    config.max_queue_size = 1000;

    falcon::EventDispatcher dispatcher(config);
    CountingListener listener;
    dispatcher.add_listener(&listener);
    dispatcher.start();

    constexpr int thread_count = 10;
    constexpr int events_per_thread = 100;
    std::vector<std::thread> threads;

    for (int i = 0; i < thread_count; ++i) {
        threads.emplace_back([&, i]() {
            for (int j = 0; j < events_per_thread; ++j) {
                falcon::TaskId task_id =
                    static_cast<falcon::TaskId>(i * events_per_thread + j);
                dispatcher.dispatch_status_changed(
                    task_id,
                    falcon::TaskStatus::Pending,
                    falcon::TaskStatus::Downloading
                );
            }
        });
    }

    for (auto& t : threads) {
        t.join();
    }

    // Wait for all events to be processed
    EXPECT_TRUE(listener.wait_for_total(thread_count * events_per_thread,
                                        std::chrono::milliseconds(5000)));
    dispatcher.stop(true);

    EXPECT_EQ(dispatcher.get_dropped_count(), 0u);
}

// Added: queue-full handling. Block the worker to force saturation without
// relying on scheduler speed; release it and drain with stop(true) so no worker hangs.
TEST(EventDispatcherTest, QueueFullHandling) {
    falcon::EventDispatcherConfig config;
    config.enable_async_dispatch = true;
    config.thread_pool_size = 1;
    config.max_queue_size = 10;

    falcon::EventDispatcher dispatcher(config);
    BlockingProgressListener listener;
    dispatcher.add_listener(&listener);
    dispatcher.start();

    falcon::ProgressInfo info;
    info.task_id = 0;
    info.total_bytes = 100;
    info.speed = 1;
    info.progress = 0.0f;

    dispatcher.dispatch_progress(0, info);
    const bool entered = listener.wait_until_entered(std::chrono::seconds(2));
    EXPECT_TRUE(entered);
    if (entered) {
        // The first event is picked up by the worker and blocks in the listener; of the
        // next 20 events, exactly 10 are queued and 10 are dropped.
        EXPECT_EQ(dispatcher.get_queue_size(), 0u);
        for (int i = 1; i <= 20; ++i) {
            info.task_id = static_cast<falcon::TaskId>(i);
            dispatcher.dispatch_progress(info.task_id, info);
        }
        EXPECT_EQ(dispatcher.get_queue_size(), 10u);
        EXPECT_EQ(dispatcher.get_dropped_count(), 10u);
    }

    listener.release();
    dispatcher.stop(true);

    if (entered) {
        EXPECT_GE(dispatcher.get_processed_count(), 11u);
    }
}

// Added: multiple listeners test
TEST(EventDispatcherTest, MultipleListeners) {
    falcon::EventDispatcherConfig config;
    config.enable_async_dispatch = false;

    falcon::EventDispatcher dispatcher(config);

    constexpr int listener_count = 5;
    std::vector<std::unique_ptr<CountingListener>> listeners;

    for (int i = 0; i < listener_count; ++i) {
        auto listener = std::make_unique<CountingListener>();
        dispatcher.add_listener(listener.get());
        listeners.push_back(std::move(listener));
    }

    dispatcher.start();

    constexpr int event_count = 10;
    for (int i = 0; i < event_count; ++i) {
        dispatcher.dispatch_status_changed(
            static_cast<falcon::TaskId>(i),
            falcon::TaskStatus::Pending,
            falcon::TaskStatus::Downloading
        );
    }

    // Every listener should receive the event
    for (const auto& listener : listeners) {
        EXPECT_TRUE(listener->wait_for_total(event_count,
                                            std::chrono::milliseconds(500)));
    }

    dispatcher.stop();
}

// Added: listener removal test
TEST(EventDispatcherTest, RemoveListener) {
    falcon::EventDispatcherConfig config;
    config.enable_async_dispatch = false;

    falcon::EventDispatcher dispatcher(config);

    auto listener1 = std::make_unique<CountingListener>();
    auto listener2 = std::make_unique<CountingListener>();

    dispatcher.add_listener(listener1.get());
    dispatcher.add_listener(listener2.get());
    dispatcher.start();

    // Dispatch an event
    dispatcher.dispatch_status_changed(
        1,
        falcon::TaskStatus::Pending,
        falcon::TaskStatus::Downloading
    );

    // Wait for the event to be processed
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // Remove one listener
    dispatcher.remove_listener(listener1.get());

    // Dispatch more events
    for (int i = 0; i < 10; ++i) {
        dispatcher.dispatch_status_changed(
            static_cast<falcon::TaskId>(i + 2),
            falcon::TaskStatus::Pending,
            falcon::TaskStatus::Downloading
        );
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // listener1 should only receive the first event
    EXPECT_EQ(listener1->status_changed.load(), 1);

    // listener2 should receive all events
    EXPECT_EQ(listener2->status_changed.load(), 11);

    dispatcher.stop();
}

// Added: error event test
TEST(EventDispatcherTest, ErrorEventDispatch) {
    falcon::EventDispatcherConfig config;
    config.enable_async_dispatch = true;

    falcon::EventDispatcher dispatcher(config);
    CountingListener listener;
    dispatcher.add_listener(&listener);
    dispatcher.start();

    constexpr int error_count = 5;
    for (int i = 0; i < error_count; ++i) {
        dispatcher.dispatch_error(static_cast<falcon::TaskId>(i),
                                  "Error message " + std::to_string(i));
    }

    EXPECT_TRUE(listener.wait_for_total(error_count,
                                        std::chrono::milliseconds(5000)));
    EXPECT_EQ(listener.errors.load(), error_count);

    dispatcher.stop(true);
}

// Added: performance test
TEST(EventDispatcherTest, PerformanceHighThroughput) {
    falcon::EventDispatcherConfig config;
    config.enable_async_dispatch = true;
    config.thread_pool_size = 4;
    config.max_queue_size = 10000;

    falcon::EventDispatcher dispatcher(config);
    CountingListener listener;
    dispatcher.add_listener(&listener);
    dispatcher.start();

    constexpr int total_events = 10000;
    auto start = std::chrono::high_resolution_clock::now();

    for (int i = 0; i < total_events; ++i) {
        falcon::ProgressInfo info;
        info.task_id = static_cast<falcon::TaskId>(i);
        info.downloaded_bytes = static_cast<falcon::Bytes>(i);
        info.total_bytes = total_events;
        info.speed = 1000;
        info.progress = static_cast<float>(i) / total_events;

        dispatcher.dispatch_progress(static_cast<falcon::TaskId>(i), info);
    }

    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

    // Should complete quickly (< 1 second)
    EXPECT_LT(duration.count(), 1000);

    dispatcher.stop(true);

    // Should have processed a large number of events
    EXPECT_GT(dispatcher.get_processed_count(), 0u);
}

//==============================================================================
// Batch S: dispatch_sync / clear_listeners / get_listener_count / is_running
// (These four public methods had zero callers before; the existing
// DispatchSyncDoesNotQueue tested the sync path of dispatch(), not dispatch_sync itself.)
//==============================================================================

// dispatch_sync bypasses the queue and ignores running_: even before start() it
// dispatches directly to all listeners on the calling thread
TEST(EventDispatcherTest, DispatchSyncDeliversImmediatelyWithoutStart) {
    falcon::EventDispatcherConfig config;
    config.enable_async_dispatch = false;

    falcon::EventDispatcher dispatcher(config);
    CountingListener listener;
    dispatcher.add_listener(&listener);

    dispatcher.dispatch_sync(std::make_shared<falcon::StatusChangedEvent>(
        1, falcon::TaskStatus::Pending, falcon::TaskStatus::Downloading));

    EXPECT_EQ(listener.status_changed.load(), 1);
    EXPECT_EQ(dispatcher.get_queue_size(), 0u);
    EXPECT_GE(dispatcher.get_processed_count(), 1u);
}

TEST(EventDispatcherTest, ListenerCountTracksAddRemoveClear) {
    falcon::EventDispatcherConfig config;
    falcon::EventDispatcher dispatcher(config);

    EXPECT_EQ(dispatcher.get_listener_count(), 0u);

    auto listener1 = std::make_unique<CountingListener>();
    auto listener2 = std::make_unique<CountingListener>();
    dispatcher.add_listener(listener1.get());
    dispatcher.add_listener(listener2.get());
    EXPECT_EQ(dispatcher.get_listener_count(), 2u);

    dispatcher.remove_listener(listener1.get());
    EXPECT_EQ(dispatcher.get_listener_count(), 1u);

    dispatcher.clear_listeners();
    EXPECT_EQ(dispatcher.get_listener_count(), 0u);
}

TEST(EventDispatcherTest, ClearListenersStopsDelivery) {
    falcon::EventDispatcherConfig config;
    config.enable_async_dispatch = false;

    falcon::EventDispatcher dispatcher(config);
    CountingListener listener;
    dispatcher.add_listener(&listener);
    dispatcher.clear_listeners();
    dispatcher.start();

    dispatcher.dispatch_status_changed(
        1, falcon::TaskStatus::Pending, falcon::TaskStatus::Downloading);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    EXPECT_EQ(listener.total(), 0);

    dispatcher.stop();
}

TEST(EventDispatcherTest, IsRunningReflectsLifecycle) {
    falcon::EventDispatcherConfig config;
    config.enable_async_dispatch = true;
    config.thread_pool_size = 1;

    falcon::EventDispatcher dispatcher(config);
    EXPECT_FALSE(dispatcher.is_running());

    dispatcher.start();
    EXPECT_TRUE(dispatcher.is_running());

    dispatcher.stop(true);
    EXPECT_FALSE(dispatcher.is_running());
}

TEST(EventDispatcherTest, ErrorFileInfoCustomEventsAndThrowingExecutor) {
    falcon::EventDispatcherConfig config;
    config.enable_async_dispatch = false;
    falcon::EventDispatcher dispatcher(config);
    CountingListener listener;
    dispatcher.add_listener(&listener);
    dispatcher.start();

    falcon::FileInfo info;
    info.url = "https://example.com/file.bin";
    info.filename = "file.bin";
    dispatcher.dispatch_error(3, "network down");
    dispatcher.dispatch_file_info(3, info);
    dispatcher.dispatch_custom("custom.event", "payload");
    EXPECT_GE(listener.errors.load(), 1);
    EXPECT_EQ(dispatcher.get_processed_count(), 3u);

    // A throwing host executor must not leak pending callbacks or escape.
    dispatcher.set_callback_executor([](std::function<void()>) {
        throw std::runtime_error("executor unavailable");
    });
    dispatcher.dispatch_status_changed(3, falcon::TaskStatus::Pending,
                                       falcon::TaskStatus::Downloading);
    dispatcher.drain_callbacks();
    dispatcher.stop(true);
}

TEST(EventDispatcherTest, DefaultListenerQueriesAndUnknownStatusName) {
    falcon::IEventListener listener;
    EXPECT_EQ(listener.query_speed_limit(123), 0u);
    const auto budgets = listener.query_transfer_budgets(123);
    EXPECT_TRUE(budgets.flow_budget == nullptr);
    EXPECT_TRUE(budgets.bandwidth_budget == nullptr);
    EXPECT_STREQ(falcon::to_string(static_cast<falcon::TaskStatus>(999)), "Unknown");
    falcon::SpeedLimitEvent speed_event(1, 100, 200);
    EXPECT_EQ(speed_event.current_speed, 100u);
    EXPECT_EQ(speed_event.limit, 200u);
}

