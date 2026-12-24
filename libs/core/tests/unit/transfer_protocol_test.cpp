#include <falcon/download_engine.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/transfer_protocol.hpp>
#include <falcon/protocol_registry.hpp>
#include <falcon/task_manager.hpp>
#include <falcon/download_task.hpp>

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


TEST(NativeRegistryFactory104jTest, ITransferProtocolDoesNotWrapIntoLegacyVtable) {
    ProtocolRegistry registry;
    registry.register_protocol(std::make_unique<MemoryTransferProtocol>());

    EXPECT_EQ(registry.get_handler("memory"), nullptr);
    EXPECT_EQ(registry.get_handler_for_url("memory://payload"), nullptr);
    EXPECT_TRUE(registry.supports_url("memory://payload"));
    EXPECT_TRUE(registry.has_native_protocol_for_url("memory://payload"));
    EXPECT_EQ(registry.supported_schemes().size(), 1u);

    TransferSessionParameters params;
    params.task = {"native-reg", 1};
    params.generation = 1;
    params.url = "memory://payload";
    auto session = registry.create_native_session("memory://payload", params);
    ASSERT_NE(session, nullptr);

    std::vector<TransferEventKind> kinds;
    TransferEventGate gate(params.task, params.generation,
                           [&](const TransferEvent& e) { kinds.push_back(e.kind); });
    TransferEventEmitter emitter(params.task, params.generation, gate);
    TransferWriteBarrier writes;
    session->run(emitter, writes, [] { return false; });
    ASSERT_EQ(kinds.size(), 3u);
    EXPECT_EQ(kinds.back(), TransferEventKind::Completed);
}

TEST(NativeRegistryFactory104jTest, RegisterSessionFactoryRunsWithoutAnyLegacyHandler) {
    ProtocolRegistry registry;
    NativeProtocolRegistration entry;
    entry.protocol_name = "factory-only";
    entry.supported_schemes = {"factoryonly"};
    entry.can_handle = [](const std::string& url) {
        return url.rfind("factoryonly://", 0) == 0;
    };
    entry.create_session = [](const TransferSessionParameters& p) {
        class FactorySession final : public TransferSession {
        public:
            explicit FactorySession(TransferSessionParameters p_) : p_(std::move(p_)) {}
            const TransferSessionParameters& parameters() const noexcept override { return p_; }
            void run(TransferEventEmitter& events, TransferWriteBarrier&,
                     const std::function<bool()>& cancelled) override {
                if (cancelled()) return;
                events.emit(TransferEventKind::Progress, 42, 42, 0);
                events.emit(TransferEventKind::Completed, 42, 42, 0);
            }
        private:
            TransferSessionParameters p_;
        };
        return std::make_unique<FactorySession>(p);
    };
    registry.register_session_factory(std::move(entry));

    EXPECT_EQ(registry.get_handler_for_url("factoryonly://x"), nullptr);

    TaskManagerConfig config;
    config.node_id = "factory-node";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.set_protocol_registry(&registry);
    manager.start();

    auto task = std::make_shared<DownloadTask>(7771, "factoryonly://x", DownloadOptions{});
    manager.add_task(task);
    ASSERT_TRUE(manager.start_task(7771));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{5}));
    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(task->downloaded_bytes(), 42u);
    manager.stop();
}

}  // namespace
}  // namespace falcon
