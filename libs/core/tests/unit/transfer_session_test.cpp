#include <falcon/transfer_session.hpp>

#if FALCON_FAILURE_INJECTION
#include <falcon/detail/injection.hpp>
#endif

#include <gtest/gtest.h>

#include <stdexcept>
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

TEST(TransferSessionTest, TelemetryCarriesPeerAndSeedingSnapshots) {
    const TaskKey key{"node-a", 11};
    std::vector<TransferEvent> accepted;
    TransferEventGate gate(key, 1, [&](const TransferEvent& event) {
        accepted.push_back(event);
    });
    TransferEventEmitter emitter(key, 1, gate);

    SeedInfo seed;
    seed.uploaded_bytes = 17;
    seed.seeding_active = true;
    PeerCounts peers;
    peers.seeders = 4;
    peers.connections = 6;
    EXPECT_TRUE(emitter.emit(TransferEventKind::Telemetry, 8, 12, 3, {},
                             std::nullopt, seed, peers));

    ASSERT_EQ(accepted.size(), 1U);
    ASSERT_TRUE(accepted.front().seed_info.has_value());
    ASSERT_TRUE(accepted.front().peer_counts.has_value());
    EXPECT_EQ(accepted.front().seed_info->uploaded_bytes, 17U);
    EXPECT_TRUE(accepted.front().seed_info->seeding_active);
    EXPECT_EQ(accepted.front().peer_counts->seeders, 4U);
    EXPECT_EQ(accepted.front().peer_counts->connections, 6U);
}

TEST(TransferSessionTest, VerificationEventCarriesValueSnapshot) {
    const TaskKey key{"node-a", 12};
    std::vector<TransferEvent> accepted;
    TransferEventGate gate(key, 3, [&](const TransferEvent& event) {
        accepted.push_back(event);
    });
    TransferEventEmitter emitter(key, 3, gate);

    VerificationInfo verification;
    verification.algorithm = "sha-256";
    verification.expected_hash = "expected";
    verification.calculated_hash = "calculated";
    verification.status = VerificationStatus::Failed;
    EXPECT_TRUE(emitter.emit(TransferEventKind::Verification, 5, 5, 0, {},
                             std::nullopt, std::nullopt, std::nullopt,
                             verification));

    ASSERT_EQ(accepted.size(), 1U);
    ASSERT_TRUE(accepted.front().verification_info.has_value());
    EXPECT_EQ(accepted.front().verification_info->expected_hash, "expected");
    EXPECT_EQ(accepted.front().verification_info->calculated_hash, "calculated");
    EXPECT_EQ(accepted.front().verification_info->status,
              VerificationStatus::Failed);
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

TEST(TransferSessionTest, GateClearsTerminalFlagOnDeferredRejectAndRecoversAfterThrow) {
    const TaskKey key{"node-a", 81};
    int accept_calls = 0;
    bool throw_once = true;
    std::vector<std::uint64_t> delivered;
    TransferEventGate gate(key, 3, [&](const TransferEvent& event) {
        if (throw_once) {
            throw_once = false;
            throw std::runtime_error("host callback failed");
        }
        delivered.push_back(event.sequence);
    }, [&](const TransferEvent&) {
        // Accept on admission; reject the same terminal event during drain.
        return ++accept_calls != 2;
    });

    TransferEventEmitter emitter(key, 3, gate);
    // The second call to accept_ rejects the terminal event during drain.
    EXPECT_TRUE(emitter.emit(TransferEventKind::Completed, 8, 8));
    EXPECT_TRUE(delivered.empty());
    EXPECT_EQ(accept_calls, 2);

    // Next progress event is admitted and its forwarding failure is rethrown,
    // but the gate resets dispatching_ so later events are still delivered.
    EXPECT_THROW(emitter.emit(TransferEventKind::Progress, 4, 8, 1),
                 std::runtime_error);
    EXPECT_TRUE(emitter.emit(TransferEventKind::Completed, 8, 8));
    EXPECT_EQ(delivered, (std::vector<std::uint64_t>{3}));

    MemoryTransferSession session(TransferSessionParameters{});
    EXPECT_FALSE(session.capabilities().per_flow_budget);

#if FALCON_FAILURE_INJECTION
    TransferWriteBarrier barrier;
    int commits = 0;
    falcon::detail::ScopedInjection delay(falcon::detail::InjectPoint::TransferWriteDelay);
    EXPECT_TRUE(barrier.write([&] { ++commits; }));
    EXPECT_EQ(commits, 1);
#endif
}

} // namespace
} // namespace falcon
