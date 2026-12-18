#include <falcon/download_engine.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/transfer_protocol.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace falcon {
namespace {

class MemoryTransferSession final : public TransferSession {
public:
    explicit MemoryTransferSession(TransferSessionParameters parameters)
        : parameters_(std::move(parameters)) {}

    const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier&,
             const std::function<bool()>& cancelled) override {
        if (cancelled()) return;
        events.emit(TransferEventKind::Preparing);
        events.emit(TransferEventKind::Progress, 5, 5);
        events.emit(TransferEventKind::Completed, 5, 5);
    }

private:
    TransferSessionParameters parameters_;
};

class MemoryTransferProtocol final : public ITransferProtocol {
public:
    std::string protocol_name() const override { return "memory"; }
    std::vector<std::string> supported_schemes() const override {
        return {"memory"};
    }
    bool can_handle(const std::string& url) const override {
        return url.rfind("memory://", 0) == 0;
    }
    FileInfo get_file_info(const std::string& url,
                           const DownloadOptions&) override {
        FileInfo info;
        info.url = url;
        info.filename = "memory-payload";
        info.total_size = 5;
        return info;
    }
    std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override {
        return std::make_unique<MemoryTransferSession>(parameters);
    }
};

TEST(TransferProtocolTest, RegistersAndRunsWithoutLegacyHandlerInterface) {
    DownloadEngine engine;
    engine.register_protocol(std::make_unique<MemoryTransferProtocol>());

    const auto task = engine.add_task("memory://payload");
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(5)));
    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(task->downloaded_bytes(), 5u);
}

TEST(TransferProtocolTest, UnknownSchemeReturnsExplicitUnsupportedError) {
    DownloadEngine engine;
    engine.register_protocol(std::make_unique<MemoryTransferProtocol>());
    EXPECT_THROW((void)engine.add_task("unknown://payload"),
                 UnsupportedProtocolException);
}

}  // namespace
}  // namespace falcon
