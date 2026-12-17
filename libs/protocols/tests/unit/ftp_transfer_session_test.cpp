#include "ftp_handler.hpp"

#include <falcon/output_committer.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace falcon::protocols {
namespace {

class TemporaryDirectory final {
public:
    TemporaryDirectory() {
        path_ = std::filesystem::temp_directory_path() /
                ("falcon-ftp-session-" +
                 std::to_string(std::chrono::steady_clock::now()
                                    .time_since_epoch().count()));
        std::filesystem::create_directories(path_);
    }
    ~TemporaryDirectory() {
        (void)OutputCommitter::complete((path_ / "result.bin").string());
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }
    std::filesystem::path file(const char* name) const { return path_ / name; }
private:
    std::filesystem::path path_;
};

std::string file_url(const std::filesystem::path& path) {
    const auto absolute_path = path.generic_string();
#ifdef _WIN32
    return "file:///" + absolute_path;
#else
    return "file://" + absolute_path;
#endif
}

std::string environment_value(const char* name) {
#ifdef _WIN32
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, name) != 0 || !value) return {};
    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value = std::getenv(name);
    return value ? value : "";
#endif
}

TEST(FtpTransferSessionTest, StreamsAndPublishesLocalCurlResourceOnce) {
    TemporaryDirectory directory;
    const auto source = directory.file("source.bin");
    const auto output = directory.file("result.bin");
    const std::string payload(32 * 1024, 'F');
    {
        std::ofstream file(source, std::ios::binary);
        file.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    }

    FtpHandler handler;
    TransferSessionParameters parameters;
    parameters.task = {"ftp-session", 1};
    parameters.generation = 2;
    const auto ftp_url = environment_value("FALCON_TEST_FTP_URL");
    parameters.url = ftp_url.empty() ? file_url(source) : ftp_url;
    parameters.output_path = output.string();
    parameters.flow_budget = std::make_shared<DataFlowBudget>(1, 1, 1);
    parameters.write_buffer_budget = std::make_shared<PendingWriteBudget>(256, 128);
    parameters.bandwidth_budget = std::make_shared<BandwidthBudget>(0, 64);
    auto session = handler.create_session(parameters);
    ASSERT_NE(session, nullptr);
    EXPECT_TRUE(session->capabilities().pending_write_backpressure);

    std::vector<TransferEvent> events_seen;
    TransferEventGate gate(parameters.task, parameters.generation,
        [&](const TransferEvent& event) { events_seen.push_back(event); });
    TransferEventEmitter events(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;
    session->run(events, writes, [] { return false; });

    std::ifstream file(output, std::ios::binary);
    const std::string actual{std::istreambuf_iterator<char>(file),
                             std::istreambuf_iterator<char>()};
    EXPECT_EQ(actual, payload);
    EXPECT_EQ(parameters.flow_budget->active(), 0u);
    EXPECT_EQ(parameters.write_buffer_budget->used_bytes(), 0u);
    EXPECT_EQ(std::count_if(events_seen.begin(), events_seen.end(), [](const auto& event) {
        return event.kind == TransferEventKind::Completed ||
               event.kind == TransferEventKind::Failed ||
               event.kind == TransferEventKind::Cancelled;
    }), 1);
    ASSERT_FALSE(events_seen.empty());
    EXPECT_EQ(events_seen.back().kind, TransferEventKind::Completed);
}

TEST(FtpTransferSessionTest, PreCancelledSessionDoesNotCreateOutputOrTerminalEvent) {
    TemporaryDirectory directory;
    const auto source = directory.file("source.bin");
    const auto output = directory.file("cancelled.bin");
    {
        std::ofstream file(source, std::ios::binary);
        file << "cancel me";
    }

    FtpHandler handler;
    TransferSessionParameters parameters;
    parameters.task = {"ftp-session", 2};
    parameters.generation = 3;
    parameters.url = file_url(source);
    parameters.output_path = output.string();
    auto session = handler.create_session(parameters);
    std::vector<TransferEvent> events_seen;
    TransferEventGate gate(parameters.task, parameters.generation,
        [&](const TransferEvent& event) { events_seen.push_back(event); });
    TransferEventEmitter events(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;

    session->run(events, writes, [] { return true; });

    EXPECT_FALSE(std::filesystem::exists(output));
    EXPECT_TRUE(events_seen.empty());
}

TEST(FtpTransferSessionTest, LiveTaskRateChangeAppliesWhileReceiving) {
    TemporaryDirectory directory;
    const auto source = directory.file("large-source.bin");
    const auto output = directory.file("large-result.bin");
    const std::string payload(2 * 1024 * 1024, 'R');
    {
        std::ofstream file(source, std::ios::binary);
        file.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    }

    auto live_limit = std::make_shared<std::atomic<BytesPerSecond>>(1);
    FtpHandler handler;
    TransferSessionParameters parameters;
    parameters.task = {"ftp-session", 3};
    parameters.generation = 4;
    parameters.url = file_url(source);
    parameters.output_path = output.string();
    parameters.rate_limit = 1;
    parameters.rate_limit_provider = [live_limit] { return live_limit->load(); };
    parameters.write_buffer_budget = std::make_shared<PendingWriteBudget>(256 * 1024,
                                                                          128 * 1024);
    parameters.bandwidth_budget = std::make_shared<BandwidthBudget>(0, 1024);
    auto session = handler.create_session(parameters);
    std::vector<TransferEvent> events_seen;
    TransferEventGate gate(parameters.task, parameters.generation,
        [&](const TransferEvent& event) { events_seen.push_back(event); });
    TransferEventEmitter events(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;
    std::exception_ptr failure;
    std::thread worker([&] {
        try {
            session->run(events, writes, [] { return false; });
        } catch (...) {
            failure = std::current_exception();
        }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    live_limit->store(0);
    worker.join();

    ASSERT_EQ(failure, nullptr);
    std::ifstream file(output, std::ios::binary);
    const std::string actual{std::istreambuf_iterator<char>(file),
                             std::istreambuf_iterator<char>()};
    EXPECT_EQ(actual, payload);
    ASSERT_FALSE(events_seen.empty());
    EXPECT_EQ(events_seen.back().kind, TransferEventKind::Completed);
}

TEST(FtpTransferSessionTest, ActiveTransferCancellationDrainsWritesAndReleasesBudgets) {
    TemporaryDirectory directory;
    const auto source = directory.file("cancel-source.bin");
    {
        std::ofstream file(source, std::ios::binary);
        const std::string payload(4 * 1024 * 1024, 'C');
        file.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    }
    const auto ftp_url = environment_value("FALCON_TEST_FTP_CANCEL_URL");
    FtpHandler handler;
    TransferSessionParameters parameters;
    parameters.task = {"ftp-session", 4};
    parameters.generation = 5;
    parameters.url = ftp_url.empty() ? file_url(source) : ftp_url;
    parameters.output_path = directory.file("cancelled.bin").string();
    // A local file source remains active after its initial burst so default
    // test runs can exercise cancellation without an external FTP daemon.
    parameters.rate_limit = ftp_url.empty() ? 32 * 1024 : 0;
    parameters.flow_budget = std::make_shared<DataFlowBudget>(1, 1, 1);
    parameters.write_buffer_budget = std::make_shared<PendingWriteBudget>(64 * 1024,
                                                                          32 * 1024);
    parameters.bandwidth_budget = std::make_shared<BandwidthBudget>(0, 64 * 1024);
    auto session = handler.create_session(parameters);

    std::mutex events_mutex;
    std::vector<TransferEvent> events_seen;
    std::atomic<bool> observed_progress{false};
    TransferEventGate gate(parameters.task, parameters.generation,
        [&](const TransferEvent& event) {
            std::lock_guard<std::mutex> lock(events_mutex);
            events_seen.push_back(event);
            if (event.kind == TransferEventKind::Progress && event.downloaded > 0) {
                observed_progress.store(true);
            }
        });
    TransferEventEmitter events(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;
    std::atomic<bool> cancelled{false};
    std::exception_ptr failure;
    std::thread worker([&] {
        try {
            session->run(events, writes, [&] { return cancelled.load(); });
        } catch (...) {
            failure = std::current_exception();
        }
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!observed_progress.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const bool started = observed_progress.load();
    cancelled.store(true);
    writes.cancel_and_wait();
    worker.join();

    ASSERT_TRUE(started) << "FTP server did not deliver transfer progress";
    EXPECT_EQ(failure, nullptr);
    EXPECT_EQ(parameters.flow_budget->active(), 0u);
    EXPECT_EQ(parameters.write_buffer_budget->used_bytes(), 0u);
    std::lock_guard<std::mutex> lock(events_mutex);
    EXPECT_EQ(std::count_if(events_seen.begin(), events_seen.end(), [](const auto& event) {
        return event.kind == TransferEventKind::Completed ||
               event.kind == TransferEventKind::Failed ||
               event.kind == TransferEventKind::Cancelled;
    }), 0);
}

}  // namespace
}  // namespace falcon::protocols
