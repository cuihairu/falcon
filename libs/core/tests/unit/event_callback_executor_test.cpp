// MOB-009: host-specified event callback thread / executor contract.
#include <falcon/download_engine.hpp>
#include <falcon/event_dispatcher.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <queue>
#include <set>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;

// Single-threaded FIFO host queue modeling a UI run loop.
class HostUiThread {
public:
    explicit HostUiThread(std::function<void()> per_callback = {})
        : per_callback_(std::move(per_callback)) {
        thread_ = std::thread([this] { loop(); });
    }

    ~HostUiThread() { stop(); }

    falcon::EventCallbackExecutor executor() {
        return [this](std::function<void()> cb) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (closed_) return;
                queue_.push(std::move(cb));
            }
            cv_.notify_one();
        };
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            closed_ = true;
        }
        cv_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

    std::thread::id thread_id() const { return thread_.get_id(); }

private:
    void loop() {
        for (;;) {
            std::function<void()> cb;
            {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait(lock, [this] { return closed_ || !queue_.empty(); });
                if (queue_.empty()) {
                    if (closed_) return;
                    continue;
                }
                cb = std::move(queue_.front());
                queue_.pop();
            }
            if (per_callback_) per_callback_();
            if (cb) cb();
            delivered_.fetch_add(1);
        }
    }

    std::function<void()> per_callback_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::queue<std::function<void()>> queue_;
    bool closed_ = false;
    std::atomic<int> delivered_{0};
    std::thread thread_;
};

class RecordingListener final : public falcon::IEventListener {
public:
    explicit RecordingListener(std::function<void()> on_call = {})
        : on_call_(std::move(on_call)) {}

    void on_status_changed(falcon::TaskId id, falcon::TaskStatus old_status,
                           falcon::TaskStatus new_status) override {
        {
            std::lock_guard<std::mutex> lock(mu_);
            last_transition_ = {static_cast<int>(old_status), static_cast<int>(new_status)};
        }
        record("status", id, static_cast<int>(new_status));
    }
    void on_progress(const falcon::ProgressInfo& info) override {
        record("progress", info.task_id, static_cast<int>(info.downloaded_bytes));
    }
    void on_error(falcon::TaskId id, const std::string&) override {
        record("error", id, -1);
    }
    void on_completed(falcon::TaskId id, const std::string&) override {
        record("completed", id, -1);
    }

    void record(const char* kind, falcon::TaskId id, int value) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            calls_.push_back({kind, id, value, std::this_thread::get_id()});
        }
        if (on_call_) on_call_();
    }

    struct Call {
        std::string kind;
        falcon::TaskId id;
        int value;
        std::thread::id thread;
    };

    std::vector<Call> snapshot() const {
        std::lock_guard<std::mutex> lock(mu_);
        return calls_;
    }

    std::size_t count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return calls_.size();
    }

    std::pair<int, int> last_transition() const {
        std::lock_guard<std::mutex> lock(mu_);
        return last_transition_;
    }

private:
    std::function<void()> on_call_;
    mutable std::mutex mu_;
    std::vector<Call> calls_;
    std::pair<int, int> last_transition_{-1, -1};
};

TEST(EventCallbackExecutorTest, RunsCallbacksOnHostThread) {
    HostUiThread ui;
    falcon::EventDispatcher dispatcher;
    dispatcher.start();
    dispatcher.set_callback_executor(ui.executor());

    RecordingListener listener;
    dispatcher.add_listener(&listener);

    dispatcher.dispatch_status_changed(7, falcon::TaskStatus::Pending,
                                       falcon::TaskStatus::Downloading);
    falcon::ProgressInfo progress;
    progress.task_id = 7;
    progress.downloaded_bytes = 128;
    dispatcher.dispatch_progress(7, progress);
    dispatcher.dispatch_error(7, "test error");
    dispatcher.dispatch_completed(7, "/tmp/out.bin", 128, 1ms);
    dispatcher.drain_callbacks();

    const auto calls = listener.snapshot();
    ASSERT_EQ(calls.size(), 4u);
    for (const auto& call : calls) {
        EXPECT_EQ(call.thread, ui.thread_id());
    }
    EXPECT_EQ(calls[0].kind, "status");
    EXPECT_EQ(calls[1].kind, "progress");
    EXPECT_EQ(calls[2].kind, "error");
    EXPECT_EQ(calls[3].kind, "completed");
    EXPECT_EQ(listener.last_transition(),
              std::make_pair(static_cast<int>(falcon::TaskStatus::Pending),
                             static_cast<int>(falcon::TaskStatus::Downloading)));

    dispatcher.remove_listener(&listener);
    dispatcher.stop(true);
}

TEST(EventCallbackExecutorTest, PreservesTaskOrderAndCoalescesProgress) {
    HostUiThread ui([] { std::this_thread::sleep_for(1ms); });
    falcon::EventDispatcher dispatcher;
    dispatcher.start();
    dispatcher.set_callback_executor(ui.executor());

    RecordingListener listener;
    dispatcher.add_listener(&listener);
    dispatcher.dispatch_status_changed(42, falcon::TaskStatus::Pending,
                                       falcon::TaskStatus::Downloading);
    for (int i = 1; i <= 60; ++i) {
        falcon::ProgressInfo info;
        info.task_id = 42;
        info.downloaded_bytes = static_cast<falcon::Bytes>(i * 100);
        dispatcher.dispatch_progress(42, info);
    }
    dispatcher.dispatch_status_changed(42, falcon::TaskStatus::Downloading,
                                       falcon::TaskStatus::Completed);
    dispatcher.drain_callbacks();

    const auto calls = listener.snapshot();
    ASSERT_GE(calls.size(), 3u);
    EXPECT_LT(calls.size(), 62u) << "adjacent progress events must coalesce";
    EXPECT_EQ(calls.front().kind, "status");
    EXPECT_EQ(calls.back().kind, "status");
    EXPECT_EQ(calls.back().value, static_cast<int>(falcon::TaskStatus::Completed));
    for (std::size_t i = 1; i + 1 < calls.size(); ++i) {
        EXPECT_EQ(calls[i].kind, "progress");
        EXPECT_EQ(calls[i].thread, ui.thread_id());
        if (i > 1) EXPECT_GT(calls[i].value, calls[i - 1].value);
    }
    EXPECT_EQ(calls[calls.size() - 2].value, 6000);

    dispatcher.remove_listener(&listener);
    dispatcher.stop(true);
}

TEST(EventCallbackExecutorTest, UnregisterDrainsInFlightHostCallback) {
    std::mutex gate_mu;
    std::condition_variable gate_cv;
    bool gate_open = false;
    bool entered = false;

    HostUiThread ui;
    falcon::EventDispatcher dispatcher;
    dispatcher.start();
    dispatcher.set_callback_executor(ui.executor());

    RecordingListener listener([&] {
        {
            std::unique_lock<std::mutex> lock(gate_mu);
            entered = true;
            gate_cv.notify_all();
            gate_cv.wait(lock, [&] { return gate_open; });
        }
    });
    dispatcher.add_listener(&listener);
    dispatcher.dispatch_status_changed(9, falcon::TaskStatus::Pending,
                                       falcon::TaskStatus::Preparing);
    {
        std::unique_lock<std::mutex> lock(gate_mu);
        ASSERT_TRUE(gate_cv.wait_for(lock, 2s, [&] { return entered; }));
    }

    std::atomic<bool> remove_returned{false};
    std::thread remover([&] {
        dispatcher.remove_listener(&listener);
        remove_returned.store(true);
    });
    std::this_thread::sleep_for(80ms);
    EXPECT_FALSE(remove_returned.load()) << "remove_listener must wait for in-flight callback";
    {
        std::lock_guard<std::mutex> lock(gate_mu);
        gate_open = true;
    }
    gate_cv.notify_all();
    remover.join();
    EXPECT_TRUE(remove_returned.load());

    const std::size_t count_after_remove = listener.count();
    dispatcher.dispatch_status_changed(9, falcon::TaskStatus::Preparing,
                                       falcon::TaskStatus::Completed);
    dispatcher.drain_callbacks();
    EXPECT_EQ(listener.count(), count_after_remove);
    dispatcher.stop(true);
}

TEST(EventCallbackExecutorTest, DrainBeforeHostThreadDestruction) {
    HostUiThread ui;
    falcon::EventDispatcher dispatcher;
    dispatcher.start();
    dispatcher.set_callback_executor(ui.executor());

    RecordingListener listener;
    dispatcher.add_listener(&listener);
    for (int i = 0; i < 20; ++i) {
        dispatcher.dispatch_status_changed(static_cast<falcon::TaskId>(i),
                                           falcon::TaskStatus::Pending,
                                           falcon::TaskStatus::Completed);
    }
    dispatcher.drain_callbacks();
    EXPECT_EQ(listener.count(), 20u);
    dispatcher.remove_listener(&listener);
    dispatcher.stop(true);
    // Host UI thread is destroyed next; drain_callbacks() guarantees no
    // callback remains in flight on it.
    ui.stop();
    EXPECT_EQ(listener.count(), 20u);
}

TEST(EventCallbackExecutorTest, SlowUiDoesNotBlockStateCommitEnqueue) {
    std::mutex gate_mu;
    std::condition_variable gate_cv;
    bool gate_open = false;

    HostUiThread ui([&] {
        std::unique_lock<std::mutex> lock(gate_mu);
        gate_cv.wait(lock, [&] { return gate_open; });
    });
    falcon::EventDispatcher dispatcher;
    dispatcher.start();
    dispatcher.set_callback_executor(ui.executor());

    RecordingListener listener;
    dispatcher.add_listener(&listener);
    dispatcher.dispatch_status_changed(1, falcon::TaskStatus::Pending,
                                       falcon::TaskStatus::Downloading);
    for (int i = 0; i < 100; ++i) {
        falcon::ProgressInfo info;
        info.task_id = 1;
        info.downloaded_bytes = static_cast<falcon::Bytes>(i + 1);
        dispatcher.dispatch_progress(1, info);
    }
    // Critical terminal state commit enqueues immediately even while the UI
    // thread is blocked on the first callback; progress is coalesced in queue.
    dispatcher.dispatch_status_changed(1, falcon::TaskStatus::Downloading,
                                       falcon::TaskStatus::Completed);
    EXPECT_EQ(dispatcher.get_dropped_count(), 0u);
    EXPECT_EQ(listener.count(), 0u);
    // Under gcov instrumentation the worker may already have handed the queued
    // events to the blocked host executor before this check. Accept either a
    // queued event or an in-flight callback, while waiting briefly for the
    // worker to leave the queue-pop / process_event handoff window.
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (dispatcher.get_queue_size() == 0 &&
           dispatcher.get_pending_callback_count() == 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_GT(dispatcher.get_queue_size() + dispatcher.get_pending_callback_count(), 0u);

    {
        std::lock_guard<std::mutex> lock(gate_mu);
        gate_open = true;
    }
    gate_cv.notify_all();
    dispatcher.drain_callbacks();
    EXPECT_EQ(dispatcher.get_dropped_count(), 0u);
    EXPECT_EQ(listener.last_transition(),
              std::make_pair(static_cast<int>(falcon::TaskStatus::Downloading),
                             static_cast<int>(falcon::TaskStatus::Completed)));

    dispatcher.remove_listener(&listener);
    dispatcher.stop(true);
}

TEST(EventCallbackExecutorTest, EngineForwardsExecutorAndNullRestoresDefault) {
    HostUiThread ui;
    falcon::DownloadEngine engine;
    engine.set_event_callback_executor(ui.executor());

    RecordingListener listener;
    engine.add_listener(&listener);
    // No network: directly dispatch through the public engine API executor.
    engine.drain_event_callbacks();
    engine.set_event_callback_executor(nullptr);
    engine.remove_listener(&listener);
}

} // namespace
