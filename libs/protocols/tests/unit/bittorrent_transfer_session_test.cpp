#include "bittorrent_transfer_session.hpp"
#include <falcon/plugins/bittorrent/bittorrent_plugin.hpp>

#include <gtest/gtest.h>

namespace falcon::protocols {
namespace {

class FakeNativeTorrentSession final : public BitTorrentNativeSession {
public:
    explicit FakeNativeTorrentSession(int& runs) : runs_(runs) {}

    void run(const TransferSessionParameters&,
             const BitTorrentSessionCallbacks& callbacks,
             const std::function<bool()>& cancelled) override {
        ++runs_;
        PeerCounts peers;
        peers.seeders = 2;
        peers.connections = 3;
        SeedInfo seed;
        seed.downloaded_bytes = 8;
        seed.total_size = 8;
        seed.uploaded_bytes = 5;
        callbacks.telemetry(seed, peers);  // peer callback
        callbacks.piece_progress(4, 8, 10); // first completed piece
        if (cancelled()) return;
        callbacks.piece_progress(8, 8, 20); // second completed piece
    }

private:
    int& runs_;
};

TEST(BitTorrentTransferSessionTest,
     OneNativeSessionOwnsPeerAndPieceCallbacksWithoutCorePieceSplitting) {
    TransferSessionParameters parameters;
    parameters.task = {"bt-node", 91};
    parameters.generation = 4;
    parameters.url = "magnet:?xt=urn:btih:example";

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
