// MED-002: random access read semantics (short read / cancel / timeout / EOF / close).
#include <falcon/media/random_access_reader.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace falcon::media;

class FakeClock {
public:
    DeadlineMs now() const { return now_.load(); }
    void advance(DeadlineMs delta) { now_.fetch_add(delta); }
    SteadyClockMs executor() { return [this] { return now(); }; }

private:
    std::atomic<DeadlineMs> now_{1000};
};

struct Step {
    ByteReadStatus status = ByteReadStatus::Ok;
    std::string bytes;
    DeadlineMs advance_ms = 0;
};

class ScriptedUpstream final : public IByteSource {
public:
    explicit ScriptedUpstream(std::vector<Step> steps,
                              std::function<void(std::size_t)> on_step = {})
        : steps_(std::move(steps)), on_step_(std::move(on_step)) {}

    bool supports_random_access() const override { return true; }
    void cancel_pending_reads(std::uint64_t) override {}

    ByteReadResult read_at(const ByteReadRequest& request,
                           void* destination,
                           std::size_t capacity) override {
        std::size_t index = 0;
        {
            std::lock_guard<std::mutex> lock(mu_);
            index = cursor_ < steps_.size() ? cursor_++ : steps_.size() - 1;
        }
        if (on_step_) on_step_(index);

        const Step& step = steps_.at(index);
        if (step.advance_ms > 0 && clock_) clock_->advance(step.advance_ms);
        const std::size_t count = std::min({step.bytes.size(),
                                            static_cast<std::size_t>(request.max_bytes),
                                            capacity});
        if (count > 0) std::memcpy(destination, step.bytes.data(), count);
        return {step.status, static_cast<ByteCount>(count), step.status ==
                ByteReadStatus::VersionChanged ? 9u : 0u};
    }

    void set_clock(FakeClock* clock) { clock_ = clock; }
    std::size_t calls() const { return cursor_.load(); }

private:
    mutable std::mutex mu_;
    std::vector<Step> steps_;
    std::function<void(std::size_t)> on_step_;
    FakeClock* clock_ = nullptr;
    std::atomic<std::size_t> cursor_{0};
};

ByteReadRequest make_request(ByteOffset offset, ByteCount bytes,
                             DeadlineMs budget = 100, std::uint64_t generation = 1) {
    return {offset, bytes, budget, generation, 7};
}

TEST(RandomAccessReaderTest, CoalescesShortReadsAndClampsToTotalSize) {
    FakeClock clock;
    auto upstream = std::make_shared<ScriptedUpstream>(std::vector<Step>{
        {ByteReadStatus::ShortRead, "abc"},
        {ByteReadStatus::ShortRead, "def"},
        {ByteReadStatus::Ok, "ghi"},
    });
    upstream->set_clock(&clock);
    RandomAccessReader reader(upstream, 8, 7, clock.executor());

    char buffer[16] = {};
    const auto result = reader.read_at(make_request(2, 10), buffer, sizeof(buffer));
    EXPECT_EQ(result.status, ByteReadStatus::Ok);
    EXPECT_EQ(result.bytes_read, 6u);
    EXPECT_EQ(std::string(buffer, 6), "abcdef");
    EXPECT_EQ(upstream->calls(), 2u);

    const auto at_end = reader.read_at(make_request(8, 4), buffer, sizeof(buffer));
    EXPECT_EQ(at_end.status, ByteReadStatus::Eof);
    EXPECT_EQ(at_end.bytes_read, 0u);

    const auto beyond = reader.read_at(make_request(100, 4), buffer, sizeof(buffer));
    EXPECT_EQ(beyond.status, ByteReadStatus::Eof);
}

TEST(RandomAccessReaderTest, TimeoutAndZeroBudgetAreDistinguished) {
    FakeClock clock;
    auto upstream = std::make_shared<ScriptedUpstream>(std::vector<Step>{
        {ByteReadStatus::ShortRead, "ab", 20},
        {ByteReadStatus::ShortRead, "cd", 20},
    });
    upstream->set_clock(&clock);
    RandomAccessReader reader(upstream, 100, 7, clock.executor());

    char buffer[16] = {};
    const auto partial = reader.read_at(make_request(0, 10, 15), buffer, sizeof(buffer));
    EXPECT_EQ(partial.status, ByteReadStatus::ShortRead);
    EXPECT_EQ(partial.bytes_read, 2u);
    EXPECT_EQ(std::string(buffer, 2), "ab");

    const auto immediate = reader.read_at(make_request(0, 10, 0), buffer, sizeof(buffer));
    EXPECT_EQ(immediate.status, ByteReadStatus::Timeout);
    EXPECT_EQ(immediate.bytes_read, 0u);
}

TEST(RandomAccessReaderTest, CancelByGenerationBeforeRead) {
    FakeClock clock;
    auto upstream = std::make_shared<ScriptedUpstream>(std::vector<Step>{
        {ByteReadStatus::ShortRead, "xy"},
        {ByteReadStatus::Ok, "zw"},
    });
    upstream->set_clock(&clock);
    RandomAccessReader reader(upstream, 100, 7, clock.executor());

    char buffer[16] = {};
    reader.cancel_pending_reads(5);
    EXPECT_EQ(reader.read_at(make_request(0, 4, 100, 5), buffer, sizeof(buffer)).status,
              ByteReadStatus::Cancelled);
    EXPECT_EQ(upstream->calls(), 0u);
    const auto allowed = reader.read_at(make_request(0, 4, 100, 6), buffer, sizeof(buffer));
    EXPECT_EQ(allowed.status, ByteReadStatus::Ok);
    EXPECT_EQ(std::string(buffer, 4), "xyzw");
    reader.cancel_pending_reads(7);
    EXPECT_EQ(reader.read_at(make_request(0, 4, 100, 7), buffer, sizeof(buffer)).status,
              ByteReadStatus::Cancelled);
    EXPECT_EQ(upstream->calls(), 2u);
}

TEST(RandomAccessReaderTest, CancelDuringActiveReadDiscardsLateBytes) {
    FakeClock clock;
    std::shared_ptr<RandomAccessReader> reader;
    auto upstream = std::make_shared<ScriptedUpstream>(
        std::vector<Step>{
            {ByteReadStatus::ShortRead, "ab"},
            {ByteReadStatus::Ok, "cd"},
        },
        [&](std::size_t index) {
            if (index == 0 && reader) reader->cancel_pending_reads(7);
        });
    upstream->set_clock(&clock);
    reader = std::make_shared<RandomAccessReader>(upstream, 100, 7, clock.executor());

    char buffer[16] = {};
    const auto result = reader->read_at(make_request(0, 4, 100, 7), buffer, sizeof(buffer));
    EXPECT_EQ(result.status, ByteReadStatus::Cancelled);
    EXPECT_EQ(result.bytes_read, 0u) << "bytes delivered after cancellation must be discarded";
}

TEST(RandomAccessReaderTest, ConcurrentCloseStopsInFlightRead) {
    FakeClock clock;
    std::mutex gate_mu;
    std::condition_variable gate_cv;
    bool first_done = false;
    bool release_second = false;
    std::shared_ptr<RandomAccessReader> reader;

    auto upstream = std::make_shared<ScriptedUpstream>(
        std::vector<Step>{
            {ByteReadStatus::ShortRead, "ab"},
            {ByteReadStatus::ShortRead, "cd"},
        },
        [&](std::size_t index) {
            if (index == 0) {
                std::lock_guard<std::mutex> lock(gate_mu);
                first_done = true;
                gate_cv.notify_all();
            } else {
                std::unique_lock<std::mutex> lock(gate_mu);
                gate_cv.wait(lock, [&] { return release_second; });
            }
        });
    upstream->set_clock(&clock);
    reader = std::make_shared<RandomAccessReader>(upstream, 100, 7, clock.executor());

    char buffer[16] = {};
    std::atomic<ByteReadStatus> status{ByteReadStatus::Unavailable};
    std::atomic<ByteCount> bytes{0};
    std::thread worker([&] {
        const auto result = reader->read_at(make_request(0, 8, 5000), buffer, sizeof(buffer));
        status.store(result.status);
        bytes.store(result.bytes_read);
    });

    {
        std::unique_lock<std::mutex> lock(gate_mu);
        ASSERT_TRUE(gate_cv.wait_for(lock, std::chrono::seconds(2), [&] { return first_done; }));
    }
    reader->close();
    {
        std::lock_guard<std::mutex> lock(gate_mu);
        release_second = true;
    }
    gate_cv.notify_all();
    worker.join();

    EXPECT_EQ(status.load(), ByteReadStatus::Cancelled);
    EXPECT_EQ(bytes.load(), 2u);
    EXPECT_TRUE(reader->is_closed());
}

TEST(RandomAccessReaderTest, VersionChangePropagatesObservedVersion) {
    FakeClock clock;
    auto upstream = std::make_shared<ScriptedUpstream>(std::vector<Step>{
        {ByteReadStatus::VersionChanged, "", 0},
    });
    upstream->set_clock(&clock);
    RandomAccessReader reader(upstream, 100, 7, clock.executor());

    char buffer[8] = {};
    const auto result = reader.read_at(make_request(0, 4), buffer, sizeof(buffer));
    EXPECT_EQ(result.status, ByteReadStatus::VersionChanged);
    EXPECT_EQ(result.observed_version, 9u);
}

TEST(RandomAccessReaderTest, InvalidRequestsAndNullUpstreamRejected) {
    RandomAccessReader no_upstream(nullptr, 100);
    char buffer[8] = {};
    EXPECT_FALSE(no_upstream.supports_random_access());
    EXPECT_EQ(no_upstream.read_at(make_request(0, 4), buffer, sizeof(buffer)).status,
              ByteReadStatus::Unavailable);

    auto upstream = std::make_shared<ScriptedUpstream>(std::vector<Step>{{ByteReadStatus::Ok, "abcd"}});
    RandomAccessReader reader(upstream, 100, 7);
    EXPECT_TRUE(reader.supports_random_access());
    EXPECT_EQ(reader.read_at(make_request(0, 16), buffer, sizeof(buffer)).status,
              ByteReadStatus::Unavailable);
    EXPECT_EQ(reader.read_at(make_request(0, 4), nullptr, 0).status,
              ByteReadStatus::Unavailable);
}

TEST(RandomAccessReaderTest, MaxAttemptsCapsShortReadLoop) {
    FakeClock clock;
    std::vector<Step> steps(10, {ByteReadStatus::ShortRead, "x"});
    auto upstream = std::make_shared<ScriptedUpstream>(std::move(steps));
    upstream->set_clock(&clock);
    RandomAccessReader reader(upstream, 100, 7, clock.executor(), 3);

    char buffer[16] = {};
    const auto result = reader.read_at(make_request(0, 10), buffer, sizeof(buffer));
    EXPECT_EQ(result.status, ByteReadStatus::ShortRead);
    EXPECT_EQ(result.bytes_read, 3u);
    EXPECT_EQ(std::string(buffer, 3), "xxx");
}

TEST(RandomAccessReaderTest, ConcurrentReadersSurviveClose) {
    FakeClock clock;
    std::vector<Step> steps(200, {ByteReadStatus::ShortRead, "ab"});
    auto upstream = std::make_shared<ScriptedUpstream>(std::move(steps));
    upstream->set_clock(&clock);
    RandomAccessReader reader(upstream, 4096, 7, clock.executor(), 8);

    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i) {
        readers.emplace_back([&] {
            char buffer[32] = {};
            for (int round = 0; round < 20; ++round) {
                const auto result = reader.read_at(make_request(0, 16, 5000),
                                                   buffer, sizeof(buffer));
                EXPECT_LE(result.bytes_read, 16u);
                EXPECT_NE(result.status, ByteReadStatus::Unavailable);
            }
        });
    }
    std::thread closer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        reader.close();
    });
    for (auto& t : readers) t.join();
    closer.join();
    EXPECT_TRUE(reader.is_closed());
}

} // namespace
