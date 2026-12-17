#include "ftp_handler.hpp"

#include <falcon/output_committer.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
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
    parameters.url = file_url(source);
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

}  // namespace
}  // namespace falcon::protocols
