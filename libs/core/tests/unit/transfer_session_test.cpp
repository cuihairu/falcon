#include <falcon/transfer_session.hpp>

#include <gtest/gtest.h>

#include <thread>
#include <vector>

namespace falcon {
namespace {

class MemoryTransferSession final : public TransferSession {
public:
    explicit MemoryTransferSession(TransferSessionParameters parameters)
        : parameters_(std::move(parameters)) {}

    const TransferSessionParameters& parameters() const noexcept override { return parameters_; }

    void run(TransferEventEmitter& events, TransferWriteBarrier&,
             const std::function<bool()>& cancelled) override {
        if (cancelled()) return;
        events.emit(TransferEventKind::Progress, 4, 8, 4);
        events.emit(TransferEventKind::Progress, 4, 8, 4); // repeated absolute counter
        events.emit(TransferEventKind::Progress, 3, 8, 3); // regressing counter
        events.emit(TransferEventKind::Completed, 8, 8);
        events.emit(TransferEventKind::Failed, 8, 8, 0, "late failure");
    }

private:
    const TransferSessionParameters parameters_;
};

TEST(TransferSessionTest, RunsFromCopiedParametersAndDeduplicatesEvents) {
    TransferSessionParameters parameters;
    parameters.task = {"node-a", 9};
    parameters.generation = 2;
    parameters.url = "memory://payload";
    parameters.max_connections = 3;
    std::vector<TransferEvent> accepted;
    TransferEventGate sink(parameters.task, parameters.generation,
                           [&](const TransferEvent& event) { accepted.push_back(event); });
    TransferEventEmitter emitter(parameters.task, parameters.generation, sink);
    TransferWriteBarrier writes;
    MemoryTransferSession session(parameters);

    parameters.url = "memory://mutated-after-session-created";
    session.run(emitter, writes, [] { return false; });

    EXPECT_EQ(session.parameters().url, "memory://payload");
    ASSERT_EQ(accepted.size(), 2U);
    EXPECT_EQ(accepted[0].downloaded, 4U);
    EXPECT_EQ(accepted[1].kind, TransferEventKind::Completed);
}

TEST(TransferSessionTest, CancellationIsPassedAsSessionInput) {
    TransferSessionParameters parameters;
    MemoryTransferSession session(parameters);
    int events = 0;
    TransferEventGate sink(parameters.task, parameters.generation,
                           [&](const TransferEvent&) { ++events; });
    TransferEventEmitter emitter(parameters.task, parameters.generation, sink);
    TransferWriteBarrier writes;
    session.run(emitter, writes, [] { return true; });
    EXPECT_EQ(events, 0);
}

TEST(TransferSessionTest, EventGateRejectsAnotherAttemptAndKeepsConcurrentDeliveryOrdered) {
    const TaskKey key{"node-a", 42};
    std::vector<std::uint64_t> delivered;
    TransferEventGate gate(key, 7, [&](const TransferEvent& event) {
        delivered.push_back(event.sequence);
    });

    EXPECT_FALSE(gate.publish({key, 6, 1, TransferEventKind::Progress, 1, 2, 1, {}}));
    TransferEventEmitter emitter(key, 7, gate);
    std::thread first([&] { emitter.emit(TransferEventKind::FileInfo, 0, 0, 0, "one"); });
    std::thread second([&] { emitter.emit(TransferEventKind::FileInfo, 0, 0, 0, "two"); });
    first.join();
    second.join();
    EXPECT_EQ(delivered, (std::vector<std::uint64_t>{1, 2}));
}

} // namespace
} // namespace falcon
