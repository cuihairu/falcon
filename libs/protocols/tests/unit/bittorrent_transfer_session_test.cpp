#include "bittorrent_transfer_session.hpp"
#include <falcon/plugins/bittorrent/bittorrent_plugin.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/download_task.hpp>
#include <falcon/exceptions.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace falcon::protocols {
namespace {

class FakeNativeTorrentSession final : public BitTorrentNativeSession {
public:
    explicit FakeNativeTorrentSession(int& runs) : runs_(runs) {}

    void run(const TransferSessionParameters& parameters,
             const BitTorrentSessionCallbacks& callbacks,
             const std::function<bool()>& cancelled) override {
        ++runs_;
        EXPECT_EQ(parameters.flow_budget->active(), 0u);
        EXPECT_EQ(parameters.rate_limit_provider(), 123u);
        PeerCounts peers;
        peers.seeders = 2;
        peers.connections = 3;
        SeedInfo seed;
        seed.downloaded_bytes = 8;
        seed.total_size = 8;
        seed.uploaded_bytes = 5;
        callbacks.telemetry(seed, peers);  // peer callback
        EXPECT_EQ(parameters.flow_budget->active(), 0u); // idle/native peers do not reserve per-flow leases
        callbacks.piece_progress(4, 8, 10); // first completed piece
        callbacks.wire_bytes(5);
        callbacks.wire_bytes(3);
        callbacks.wire_bytes(0);
        if (cancelled()) return;
        callbacks.piece_progress(8, 8, 20); // second completed piece
    }

private:
    int& runs_;
};

TEST(BitTorrentTransferSessionTest,
     OneNativeSessionOwnsCallbacksAndChargesWireBytesAcrossBurstBoundary) {
    TransferSessionParameters parameters;
    parameters.task = {"bt-node", 91};
    parameters.generation = 4;
    parameters.url = "magnet:?xt=urn:btih:example";
    parameters.flow_budget = std::make_shared<DataFlowBudget>(1, 1, 1);
    parameters.rate_limit = 123;
    parameters.rate_limit_provider = [] { return BytesPerSecond{123}; };
    auto budget_time = std::make_shared<std::atomic<std::int64_t>>(0);
    parameters.bandwidth_budget = std::make_shared<BandwidthBudget>(
        10, 4, [budget_time] {
            const auto ticks = budget_time->fetch_add(1);
            return BandwidthBudget::Clock::time_point(std::chrono::seconds(ticks));
        });

    int creations = 0;
    int runs = 0;
    BitTorrentTransferSession session(
        parameters, [&](const TransferSessionParameters& captured) {
            ++creations;
            EXPECT_EQ(captured.task, parameters.task);
            EXPECT_EQ(captured.generation, parameters.generation);
            return std::make_unique<FakeNativeTorrentSession>(runs);
        });
    EXPECT_EQ(creations, 1);
    EXPECT_FALSE(session.capabilities().per_flow_budget);
    EXPECT_TRUE(session.capabilities().session_rate_limit);
    EXPECT_FALSE(session.capabilities().pending_write_backpressure);

    std::vector<TransferEvent> events_seen;
    TransferEventGate gate(parameters.task, parameters.generation,
                           [&](const TransferEvent& event) {
                               events_seen.push_back(event);
                           });
    TransferEventEmitter events(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;
    session.run(events, writes, [] { return false; });

    EXPECT_EQ(runs, 1);
    ASSERT_EQ(events_seen.size(), 4U);
    EXPECT_EQ(events_seen[0].kind, TransferEventKind::Telemetry);
    ASSERT_TRUE(events_seen[0].peer_counts.has_value());
    EXPECT_EQ(events_seen[0].peer_counts->connections, 3U);
    EXPECT_EQ(events_seen[1].kind, TransferEventKind::Progress);
    EXPECT_EQ(events_seen[1].downloaded, 4U);
    EXPECT_EQ(events_seen[2].kind, TransferEventKind::Progress);
    EXPECT_EQ(events_seen[2].downloaded, 8U);
    EXPECT_EQ(events_seen[3].kind, TransferEventKind::Completed);
    EXPECT_EQ(creations, 1);  // piece callbacks never create more sessions
    EXPECT_EQ(parameters.bandwidth_budget->consumed_bytes(), 8U);
}

TEST(BitTorrentTransferSessionTest, SessionRateLimitProviderIsLiveAndSessionScoped) {
    TransferSessionParameters parameters;
    parameters.rate_limit = 400;
    std::atomic<BytesPerSecond> live_limit{300};
    parameters.rate_limit_provider = [&] { return live_limit.load(); };

    EXPECT_EQ(current_rate_limit(parameters), 300u);
    live_limit.store(900);
    EXPECT_EQ(current_rate_limit(parameters), 900u);
    parameters.rate_limit_provider = {};
    EXPECT_EQ(current_rate_limit(parameters), 400u);
}

#ifdef FALCON_USE_LIBTORRENT
TEST(BitTorrentTransferSessionTest, LibtorrentHandlerProvidesNativeTransferSession) {
    BitTorrentHandler handler;
    TransferSessionParameters parameters;
    parameters.task = {"bt-provider-node", 92};
    parameters.generation = 1;
    parameters.url = "magnet:?xt=urn:btih:0123456789012345678901234567890123456789";

    auto session = handler.create_session(parameters);

    ASSERT_NE(session, nullptr);
    EXPECT_EQ(session->parameters().task, parameters.task);
    EXPECT_EQ(session->parameters().generation, parameters.generation);
    EXPECT_EQ(session->parameters().url, parameters.url);
}
#endif

}  // namespace
}  // namespace falcon::protocols

namespace falcon::protocols {
namespace {

#ifdef FALCON_USE_LIBTORRENT

class StopSeedProbeNative final : public BitTorrentNativeSession {
public:
    explicit StopSeedProbeNative(std::shared_ptr<std::atomic<bool>> stop_flag)
        : stop_flag_(std::move(stop_flag)) {}

    void run(const TransferSessionParameters&,
             const BitTorrentSessionCallbacks& cb,
             const std::function<bool()>&) override {
        observed_stop_initial = cb.stop_seeding_requested
            ? cb.stop_seeding_requested() : false;
        stop_flag_->store(true);
        observed_stop_after = cb.stop_seeding_requested
            ? cb.stop_seeding_requested() : false;
        SeedInfo seed;
        seed.uploaded_bytes = 4096;
        PeerCounts peers;
        peers.seeders = 4;
        peers.connections = 6;
        cb.telemetry(seed, peers);
    }

    std::shared_ptr<std::atomic<bool>> stop_flag_;
    bool observed_stop_initial = true;
    bool observed_stop_after = false;
};

class SharedProbeNative final : public BitTorrentNativeSession {
public:
    explicit SharedProbeNative(std::shared_ptr<StopSeedProbeNative> p)
        : p_(std::move(p)) {}
    void run(const TransferSessionParameters& params,
             const BitTorrentSessionCallbacks& cb,
             const std::function<bool()>& c) override {
        p_->run(params, cb, c);
    }
private:
    std::shared_ptr<StopSeedProbeNative> p_;
};

TEST(BitTorrentBackendContract104hTest, NativeSessionDeliversTelemetryAndStopSeedingCallback) {
    TransferSessionParameters parameters;
    parameters.task = {"bt-104h", 7};
    parameters.generation = 2;
    parameters.url = "magnet:?xt=urn:btih:0123456789012345678901234567890123456789";

    auto stop_flag = std::make_shared<std::atomic<bool>>(false);
    auto probe = std::make_shared<StopSeedProbeNative>(stop_flag);

    BitTorrentTransferSession session(
        parameters,
        [probe](const TransferSessionParameters&) {
            return std::make_unique<SharedProbeNative>(probe);
        },
        [stop_flag] { return stop_flag->load(); });

    std::vector<TransferEvent> seen;
    TransferEventGate gate(parameters.task, parameters.generation,
                           [&](const TransferEvent& e) { seen.push_back(e); });
    TransferEventEmitter events(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;
    session.run(events, writes, [] { return false; });

    EXPECT_FALSE(probe->observed_stop_initial);
    EXPECT_TRUE(probe->observed_stop_after);
    bool saw_telemetry = false;
    int completed = 0;
    for (const auto& e : seen) {
        if (e.kind == TransferEventKind::Telemetry) {
            saw_telemetry = true;
            ASSERT_TRUE(e.seed_info.has_value());
            EXPECT_EQ(e.seed_info->uploaded_bytes, 4096u);
            ASSERT_TRUE(e.peer_counts.has_value());
            EXPECT_EQ(e.peer_counts->seeders, 4u);
        }
        if (e.kind == TransferEventKind::Completed) ++completed;
    }
    EXPECT_TRUE(saw_telemetry);
    EXPECT_EQ(completed, 1);
}
#else
TEST(BitTorrentBackendContract104hTest, DisabledBackendCreateSessionThrowsExplicitUnsupported) {
    BitTorrentHandler handler;
    TransferSessionParameters parameters;
    parameters.task = {"bt-nolt", 1};
    parameters.generation = 1;
    parameters.url = "magnet:?xt=urn:btih:0123456789012345678901234567890123456789";

    std::string message;
    try {
        auto s = handler.create_session(parameters);
        (void)s;
    } catch (const UnsupportedProtocolException& e) {
        message = e.what();
    }
    EXPECT_FALSE(message.empty());
    EXPECT_NE(message.find("libtorrent"), std::string::npos) << message;
}

TEST(BitTorrentBackendContract104hTest, DisabledBackendTaskFailsWithBackendReasonNoLegacyFallback) {
    DownloadEngine engine;
    engine.register_handler(std::make_unique<BitTorrentHandler>());

    DownloadOptions options;
    options.output_directory = std::filesystem::temp_directory_path().string();
    options.output_filename = "bt-nolt-out.bin";
    auto task = engine.add_task(
        "magnet:?xt=urn:btih:0123456789012345678901234567890123456789", options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(10)));
    EXPECT_EQ(task->status(), TaskStatus::Failed);
    EXPECT_NE(task->error_message().find("libtorrent"), std::string::npos)
        << task->error_message();
}
#endif

}  // namespace
}  // namespace falcon::protocols
