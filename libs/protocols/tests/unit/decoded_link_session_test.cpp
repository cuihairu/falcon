/**
 * @file decoded_link_session_test.cpp
 * @brief DLC-104a 委托契约核对：DecodedLinkTransferSession
 *
 * 核对 create_decoded_link_session / DecodedLinkTransferSession 的委托契约：
 * ① 子会话继承父任务标识、代次、预算与 provider（工厂只替换 url）；
 * ② run() 把父方写屏障与取消谓词原样转发给子会话；
 * ③ 子会话的结束事件只经父方事件门出去——门拒绝时不终结父任务，
 *    包装层自身不发任何事件、不吞子会话异常。
 * @date 2026-12-23
 */

#include "plugins/decoded_link_session.hpp"

#include <falcon/protocol_registry.hpp>
#include <falcon/transfer_session.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace falcon;

/// 子会话运行时观测：记录 run() 收到的屏障/取消谓词，并执行测试钩子。
struct ChildObservation {
    TransferSessionParameters parameters;
    TransferWriteBarrier* barrier = nullptr;
    std::function<bool()> cancelled;
    TransferEventEmitter* events = nullptr;
    std::function<void(TransferEventEmitter&)> on_run;
    int create_calls = 0;
};

class RecordingChildSession final : public TransferSession {
public:
    RecordingChildSession(TransferSessionParameters parameters,
                          ChildObservation& observation)
        : parameters_(std::move(parameters)), observation_(observation) {}

    const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    Capabilities capabilities() const noexcept override {
        // 非默认值，用来验证包装层转发而非掩盖子能力
        return {true, true, true};
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override {
        observation_.barrier = &writes;
        observation_.cancelled = cancelled;
        observation_.events = &events;
        if (observation_.on_run) observation_.on_run(events);
    }

private:
    TransferSessionParameters parameters_;
    ChildObservation& observation_;
};

/// 目标协议桩：实现 IProtocolHandler + ITransferSessionProvider，
/// create_session 记录收到的参数并返回记录型子会话。
class StubProvider final : public IProtocolHandler,
                           public ITransferSessionProvider {
public:
    std::string protocol_name() const override { return "stub"; }
    std::vector<std::string> supported_schemes() const override {
        return {"stub"};
    }
    bool can_handle(const std::string& url) const override {
        return url.rfind("stub://", 0) == 0;
    }
    FileInfo get_file_info(const std::string& url,
                           const DownloadOptions&) override {
        FileInfo info;
        info.url = url;
        return info;
    }
    void download(DownloadTask::Ptr, IEventListener*) override {}
    void pause(DownloadTask::Ptr) override {}
    void resume(DownloadTask::Ptr, IEventListener*) override {}
    void cancel(DownloadTask::Ptr) override {}

    std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override {
        observation.parameters = parameters;
        ++observation.create_calls;
        return std::make_unique<RecordingChildSession>(parameters, observation);
    }

    ChildObservation observation;
};

/// 收集穿过事件门的全部事件。
struct RecordingSink final : TransferEventSink {
    bool publish(const TransferEvent& event) override {
        events.push_back(event);
        return true;
    }
    std::vector<TransferEvent> events;
};

constexpr const char* kWrappedUrl = "wrap://payload";
constexpr const char* kDecodedUrl = "stub://target-file";

TransferSessionParameters makeParentParameters() {
    TransferSessionParameters parent;
    parent.task = TaskKey{"node-a", 42};
    parent.generation = 7;
    parent.url = kWrappedUrl;
    parent.output_path = "/tmp/dlc104a-out.bin";
    parent.rate_limit_provider = [] { return BytesPerSecond{123}; };
    parent.pause_requested_provider = [] { return true; };
    parent.stop_seeding_requested_provider = [] { return true; };
    parent.flow_budget = std::make_shared<DataFlowBudget>(8, 4, 4);
    parent.write_buffer_budget =
        std::make_shared<PendingWriteBudget>(1024, 256);
    parent.bandwidth_budget = std::make_shared<BandwidthBudget>(1024, 2048);
    return parent;
}

/// 建好注册表 + 父参数 + 包装会话的三件套。
struct ContractFixture {
    ProtocolRegistry registry;
    StubProvider* stub = nullptr;
    TransferSessionParameters parent;
    std::unique_ptr<TransferSession> session;

    ContractFixture() {
        auto provider = std::make_unique<StubProvider>();
        stub = provider.get();
        registry.register_handler(std::move(provider));
        parent = makeParentParameters();
        session = falcon::protocols::detail::create_decoded_link_session(
            parent, &registry, [](const std::string& url) {
                EXPECT_EQ(url, std::string(kWrappedUrl));
                return std::string(kDecodedUrl);
            });
    }
};

}  // namespace

TEST(DecodedLinkSessionContractTest,
     ChildInheritsParentIdentityGenerationAndBudgets) {
    ContractFixture fixture;
    ASSERT_NE(fixture.session, nullptr);

    // 包装层对外暴露父身份（TaskManager 用它校验任务代次）
    EXPECT_EQ(fixture.session->parameters().task, fixture.parent.task);
    EXPECT_EQ(fixture.session->parameters().generation,
              fixture.parent.generation);
    EXPECT_EQ(fixture.session->parameters().url, fixture.parent.url);

    // 子会话参数：仅 url 被替换，其余逐项继承
    const auto& child = fixture.stub->observation.parameters;
    EXPECT_EQ(fixture.stub->observation.create_calls, 1);
    EXPECT_EQ(child.task, fixture.parent.task);
    EXPECT_EQ(child.generation, fixture.parent.generation);
    EXPECT_EQ(child.url, std::string(kDecodedUrl));
    EXPECT_EQ(child.output_path, fixture.parent.output_path);
    EXPECT_TRUE(child.flow_budget == fixture.parent.flow_budget);
    EXPECT_TRUE(child.write_buffer_budget ==
                fixture.parent.write_buffer_budget);
    EXPECT_TRUE(child.bandwidth_budget == fixture.parent.bandwidth_budget);
    ASSERT_TRUE(child.rate_limit_provider);
    EXPECT_EQ(child.rate_limit_provider(), 123);
    ASSERT_TRUE(child.pause_requested_provider);
    EXPECT_TRUE(child.pause_requested_provider());
    ASSERT_TRUE(child.stop_seeding_requested_provider);
    EXPECT_TRUE(child.stop_seeding_requested_provider());

    // 能力转发子会话而非掩盖
    EXPECT_TRUE(fixture.session->capabilities().per_flow_budget);
    EXPECT_TRUE(fixture.session->capabilities().session_rate_limit);
    EXPECT_TRUE(fixture.session->capabilities().pending_write_backpressure);
}

TEST(DecodedLinkSessionContractTest,
     RunForwardsParentWriteBarrierAndCancelSignal) {
    ContractFixture fixture;
    ASSERT_NE(fixture.session, nullptr);

    RecordingSink sink;
    TransferEventGate gate(
        fixture.parent.task, fixture.parent.generation,
        [&sink](const TransferEvent& event) { sink.publish(event); });
    TransferEventEmitter emitter(fixture.parent.task, fixture.parent.generation,
                                 gate);
    TransferWriteBarrier barrier;
    std::atomic<bool> cancel_flag{false};
    auto cancelled = [&cancel_flag] { return cancel_flag.load(); };

    fixture.session->run(emitter, barrier, cancelled);

    const auto& observation = fixture.stub->observation;
    ASSERT_NE(observation.barrier, nullptr);
    EXPECT_EQ(observation.barrier, &barrier);
    ASSERT_TRUE(observation.cancelled);
    EXPECT_FALSE(observation.cancelled());
    cancel_flag.store(true);
    EXPECT_TRUE(observation.cancelled());
}

TEST(DecodedLinkSessionContractTest,
     ChildTerminalEventFlowsThroughParentGateExactlyOnce) {
    ContractFixture fixture;
    ASSERT_NE(fixture.session, nullptr);

    RecordingSink sink;
    TransferEventGate gate(
        fixture.parent.task, fixture.parent.generation,
        [&sink](const TransferEvent& event) { sink.publish(event); });
    TransferEventEmitter emitter(fixture.parent.task, fixture.parent.generation,
                                 gate);
    TransferWriteBarrier barrier;

    fixture.stub->observation.on_run = [](TransferEventEmitter& child) {
        child.emit(TransferEventKind::Progress, 10, 100, 0);
        child.emit(TransferEventKind::Completed, 100, 100, 0);
    };
    fixture.session->run(emitter, barrier, [] { return false; });

    // 包装层不补发、不改写：只有子会话发出的两条，且带父身份
    ASSERT_EQ(sink.events.size(), 2u);
    EXPECT_EQ(sink.events[0].kind, TransferEventKind::Progress);
    EXPECT_EQ(sink.events[1].kind, TransferEventKind::Completed);
    for (const auto& event : sink.events) {
        EXPECT_EQ(event.task, fixture.parent.task);
        EXPECT_EQ(event.generation, fixture.parent.generation);
    }
}

TEST(DecodedLinkSessionContractTest,
     ChildTerminalEventCannotBypassParentGateDecision) {
    ContractFixture fixture;
    ASSERT_NE(fixture.session, nullptr);

    RecordingSink sink;
    bool allow_terminal = false;
    TransferEventGate gate(
        fixture.parent.task, fixture.parent.generation,
        [&sink](const TransferEvent& event) { sink.publish(event); },
        [&allow_terminal](const TransferEvent& event) {
            const bool is_terminal =
                event.kind == TransferEventKind::Completed ||
                event.kind == TransferEventKind::Failed ||
                event.kind == TransferEventKind::Cancelled;
            return !is_terminal || allow_terminal;
        });
    TransferEventEmitter emitter(fixture.parent.task, fixture.parent.generation,
                                 gate);
    TransferWriteBarrier barrier;

    fixture.stub->observation.on_run = [&](TransferEventEmitter& child) {
        // 第一次：父门拒绝（模拟取消已排空后迟到的终态）→ 父任务不得终结
        EXPECT_FALSE(child.emit(TransferEventKind::Completed, 100, 100, 0));
        allow_terminal = true;
        // 第二次：父门放行 → 恰好一次到达
        EXPECT_TRUE(child.emit(TransferEventKind::Completed, 100, 100, 0));
    };
    fixture.session->run(emitter, barrier, [] { return false; });

    ASSERT_EQ(sink.events.size(), 1u);
    EXPECT_EQ(sink.events[0].kind, TransferEventKind::Completed);
    EXPECT_EQ(sink.events[0].task, fixture.parent.task);
    EXPECT_EQ(sink.events[0].generation, fixture.parent.generation);
}

TEST(DecodedLinkSessionContractTest,
     ChildFailurePropagatesWithoutWrapperTerminal) {
    ContractFixture fixture;
    ASSERT_NE(fixture.session, nullptr);

    RecordingSink sink;
    TransferEventGate gate(
        fixture.parent.task, fixture.parent.generation,
        [&sink](const TransferEvent& event) { sink.publish(event); });
    TransferEventEmitter emitter(fixture.parent.task, fixture.parent.generation,
                                 gate);
    TransferWriteBarrier barrier;

    fixture.stub->observation.on_run = [](TransferEventEmitter&) {
        throw std::runtime_error("child failure");
    };
    EXPECT_THROW(fixture.session->run(emitter, barrier, [] { return false; }),
                 std::runtime_error);

    // 包装层不吞异常、也不自行补发 Failed——终态由 TaskManager 统一收口
    EXPECT_TRUE(sink.events.empty());
}
