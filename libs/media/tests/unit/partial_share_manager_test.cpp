/**
 * @file partial_share_manager_test.cpp
 * @brief MED-009 verified partial-range announcement and retraction tests
 */

#include <falcon/media/partial_share_manager.hpp>

#include <gtest/gtest.h>

#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace falcon::media {
namespace {

constexpr std::uint64_t kNow = 1'700'000'000;
constexpr std::uint64_t kExpiry = 1'700'003'600;

constexpr char kShaA[] =
    "88d4266fd4e6338d13b845fcf289579d209c897823b9217da3e161936f031589";
constexpr char kShaB[] =
    "e5e088a0b66163a0a26a5e053d2a4496dc16ab6e0e3dd1adf2d16aa84a078c9d";
std::string kShaWhole(64, 'c');

ContentManifest make_manifest() {
    ContentManifest manifest;
    manifest.issuer = "issuer";
    manifest.content_id = "content-a";
    manifest.version = 1;
    manifest.total_size = 8;
    manifest.expires_at_epoch = kExpiry;
    manifest.chunks = {{0, 0, 4, kShaA}, {1, 4, 4, kShaB}};
    return manifest;
}

MediaIdentity make_identity() {
    return {"tenant-1", "account-1", "app-1"};
}

struct ScriptedSwarm {
    MediaSwarmIdentity identity = generate_media_swarm_identity();
    std::vector<std::string> methods;
    std::vector<nlohmann::json> requests;
    bool reject_retract = false;

    MediaSwarmTransport transport() {
        return [this](const std::string& method,
                      const std::string& body) -> MediaSwarmReply {
            MediaSwarmReply reply;
            methods.push_back(method);
            nlohmann::json envelope = nlohmann::json::parse(body);
            requests.push_back(envelope);
            nlohmann::json response{{"jsonrpc", "2.0"},
                                    {"id", envelope.at("id")}};
            if (method == "falcon.swarm.register") {
                const auto& params = envelope.at("params");
                response["result"] = params.contains("challenge_sig")
                                         ? nlohmann::json{{"session", "s-test"}}
                                         : nlohmann::json{{"challenge", "c"}};
            } else if (method == "falcon.swarm.announce") {
                response["result"] = {{"accepted", 1}, {"rejected", 0}};
            } else if (method == "falcon.swarm.retract" && reject_retract) {
                response["error"] = {{"code", -32005},
                                     {"message", "retract rejected"}};
            } else if (method == "falcon.swarm.retract") {
                response["result"] = {{"removed", 1}, {"unknown", 0}};
            } else {
                response["result"] = nlohmann::json::object();
            }
            reply.transport_ok = true;
            reply.http_status = 200;
            reply.body = response.dump();
            return reply;
        };
    }
};

std::unique_ptr<MediaSwarmClient> make_client(ScriptedSwarm& swarm) {
    auto client = std::make_unique<MediaSwarmClient>(MediaSwarmConfig{}, swarm.identity,
                            swarm.transport());
    EXPECT_TRUE(client->register_session().ok());
    return client;
}

ChunkVerifier verified_verifier(const ContentManifest& manifest) {
    ChunkVerifier verifier({"origin"});
    ChunkSubmission sub;
    sub.content_id = manifest.content_id;
    sub.version = manifest.version;
    sub.chunk_index = 0;
    sub.offset = 0;
    sub.source_id = "origin";
    sub.bytes = {'a', 'b', 'c', 'd'};
    // Digest must match manifest chunk 0.
    const auto result = verifier.submit(manifest, sub, kNow);
    EXPECT_TRUE(result.ok()) << result.message;
    return verifier;
}

nlohmann::json share_grant() {
    return {{"may_share_to_swarm", true}};
}

} // namespace

TEST(PartialShareManagerTest, RejectsUnverifiedUnauthorizedAndDisabledWithoutRpc) {
    ScriptedSwarm swarm;
    auto client = make_client(swarm);
    const auto manifest = make_manifest();
    const auto identity = make_identity();
    ChunkVerifier empty_verifier({"origin"});
    MediaAccessRegistry access;
    ASSERT_TRUE(access.grant(identity, {"content-a", true, false, true, kExpiry}));

    PartialShareManager manager(*client);
    EXPECT_EQ(manager.announce_range(manifest, 0, identity, empty_verifier,
                                     access, kNow).reason,
              PartialShareReject::NotVerified);

    auto verifier = verified_verifier(manifest);
    MediaAccessRegistry read_only;
    ASSERT_TRUE(read_only.grant(identity, {"content-a", true, false, false, kExpiry}));
    EXPECT_EQ(manager.announce_range(manifest, 0, identity, verifier,
                                     read_only, kNow).reason,
              PartialShareReject::ShareNotAuthorized);

    MediaAccessRegistry no_grant;
    EXPECT_EQ(manager.announce_range(manifest, 0, identity, verifier,
                                     no_grant, kNow).reason,
              PartialShareReject::ShareNotAuthorized);

    PartialShareManager no_partial(*client, {false, 0});
    EXPECT_EQ(no_partial.announce_range(manifest, 0, identity, verifier,
                                        access, kNow).reason,
              PartialShareReject::PartialRangesDisabled);

    ContentManifest expired = manifest;
    expired.expires_at_epoch = kNow - 1;
    EXPECT_EQ(manager.announce_range(expired, 0, identity, verifier,
                                     access, kNow).reason,
              PartialShareReject::ExpiredManifest);
    EXPECT_EQ(manager.announce_range(manifest, 9, identity, verifier,
                                     access, kNow).reason,
              PartialShareReject::ChunkOutOfRange);

    EXPECT_EQ(manager.denial_count(), 5u);
    EXPECT_EQ(no_partial.denial_count(), 1u);
    EXPECT_EQ(std::count(swarm.methods.begin(), swarm.methods.end(),
                         "falcon.swarm.announce"), 0);
    EXPECT_TRUE(manager.active_ranges().empty());
}

TEST(PartialShareManagerTest, AnnouncesOnlyVerifiedChunkDigest) {
    ScriptedSwarm swarm;
    auto client = make_client(swarm);
    const auto manifest = make_manifest();
    const auto identity = make_identity();
    auto verifier = verified_verifier(manifest);
    MediaAccessRegistry access;
    ASSERT_TRUE(access.grant(identity, {"content-a", true, false, true, kExpiry}));

    PartialShareManager manager(*client);
    const auto decision = manager.announce_range(manifest, 0, identity,
                                                 verifier, access, kNow);
    ASSERT_TRUE(decision.ok()) << decision.message;
    const auto active = manager.active_ranges();
    ASSERT_EQ(active.size(), 1u);
    EXPECT_EQ(active[0].content_id, "content-a");
    EXPECT_EQ(active[0].offset, 0u);
    EXPECT_EQ(active[0].length, 4u);
    EXPECT_EQ(active[0].sha256, manifest.chunks[0].sha256);
    EXPECT_NE(active[0].sha256, kShaWhole);

    const auto announce = std::find(swarm.methods.begin(), swarm.methods.end(),
                                    "falcon.swarm.announce");
    ASSERT_NE(announce, swarm.methods.end());
    const auto index = static_cast<std::size_t>(
        std::distance(swarm.methods.begin(), announce));
    EXPECT_EQ(swarm.requests[index].at("params").at("resources").at(0).at("sha256"),
              manifest.chunks[0].sha256);
    EXPECT_EQ(swarm.requests[index].at("params").at("resources").at(0).at("size"),
              4);

    EXPECT_EQ(manager.announce_range(manifest, 0, identity, verifier,
                                     access, kNow).reason,
              PartialShareReject::AlreadyAnnounced);
    EXPECT_EQ(manager.active_ranges().size(), 1u);
}

TEST(PartialShareManagerTest, EvictionRetractsAnnouncement) {
    ScriptedSwarm swarm;
    auto client = make_client(swarm);
    const auto manifest = make_manifest();
    const auto identity = make_identity();
    auto verifier = verified_verifier(manifest);
    MediaAccessRegistry access;
    ASSERT_TRUE(access.grant(identity, {"content-a", true, false, true, kExpiry}));

    PartialShareManager manager(*client);
    ASSERT_TRUE(manager.announce_range(manifest, 0, identity, verifier,
                                       access, kNow).ok());
    EXPECT_FALSE(manager.retract_range("content-a", 1, 99));
    EXPECT_TRUE(manager.retract_range("content-a", 1, 0));
    EXPECT_EQ(manager.retracted_count(), 1u);
    EXPECT_TRUE(manager.active_ranges().empty());
    ASSERT_EQ(swarm.methods.back(), "falcon.swarm.retract");
    EXPECT_EQ(swarm.requests.back().at("params").at("sha256s").at(0),
              manifest.chunks[0].sha256);
}

TEST(PartialShareManagerTest, LruEvictionRetractsOldestAnnouncement) {
    ScriptedSwarm swarm;
    auto client = make_client(swarm);
    const auto manifest = make_manifest();
    const auto identity = make_identity();
    auto verifier = verified_verifier(manifest);
    MediaAccessRegistry access;
    ASSERT_TRUE(access.grant(identity, {"content-a", true, false, true, kExpiry}));

    PartialShareManager manager(*client, {true, 2});
    ASSERT_TRUE(manager.announce_range(manifest, 0, identity, verifier,
                                       access, kNow).ok());
    // Verify chunk 1 so both ranges are announcement-eligible.
    ChunkSubmission sub;
    sub.content_id = manifest.content_id;
    sub.version = manifest.version;
    sub.chunk_index = 1;
    sub.offset = 4;
    sub.source_id = "origin";
    sub.bytes = {'e', 'f', 'g', 'h'};
    ASSERT_TRUE(verifier.submit(manifest, sub, kNow).ok());
    ASSERT_TRUE(manager.announce_range(manifest, 1, identity, verifier,
                                       access, kNow).ok());
    EXPECT_EQ(manager.active_ranges().size(), 2u);
    EXPECT_EQ(manager.evict_oldest(1), 1u);
    EXPECT_EQ(swarm.requests.back().at("params").at("sha256s").at(0),
              manifest.chunks[0].sha256);
    ASSERT_EQ(manager.active_ranges().size(), 1u);
    EXPECT_EQ(manager.active_ranges()[0].chunk_index, 1u);

    // Capacity is reclaimed after eviction.
    EXPECT_TRUE(manager.announce_range(manifest, 0, identity, verifier,
                                       access, kNow).ok());
    EXPECT_EQ(manager.active_ranges().size(), 2u);
}

TEST(PartialShareManagerTest, SweepRetractsExpiredRevokedAndUnverified) {
    ScriptedSwarm swarm;
    auto client = make_client(swarm);
    const auto manifest = make_manifest();
    const auto identity = make_identity();
    auto verifier = verified_verifier(manifest);
    MediaAccessRegistry access;
    ASSERT_TRUE(access.grant(identity, {"content-a", true, false, true, kExpiry}));

    PartialShareManager manager(*client);
    ASSERT_TRUE(manager.announce_range(manifest, 0, identity, verifier,
                                       access, kNow).ok());
    EXPECT_EQ(manager.sweep_expired_or_revoked(kExpiry, verifier, access,
                                               identity), 1u);
    EXPECT_EQ(swarm.requests.back().at("params").at("sha256s").at(0),
              manifest.chunks[0].sha256);

    // Re-announce then revoke share access.
    ASSERT_TRUE(manager.announce_range(manifest, 0, identity, verifier,
                                       access, kNow).ok());
    access.revoke(identity, "content-a");
    EXPECT_EQ(manager.sweep_expired_or_revoked(kNow, verifier, access,
                                               identity), 1u);
    EXPECT_TRUE(manager.active_ranges().empty());

    // Re-grant, announce, then corrupt chunk 0 verification.
    ASSERT_TRUE(access.grant(identity, {"content-a", true, false, true, kExpiry}));
    ASSERT_TRUE(manager.announce_range(manifest, 0, identity, verifier,
                                       access, kNow).ok());
    ChunkSubmission bad;
    bad.content_id = manifest.content_id;
    bad.version = manifest.version;
    bad.chunk_index = 0;
    bad.offset = 0;
    bad.source_id = "origin";
    bad.bytes = {'X', 'X', 'X', 'X'};
    EXPECT_FALSE(verifier.submit(manifest, bad, kNow).ok());
    EXPECT_EQ(manager.sweep_expired_or_revoked(kNow, verifier, access,
                                               identity), 1u);
    EXPECT_EQ(manager.retracted_count(), 3u);
}

TEST(PartialShareManagerTest, RetractFailureKeepsAnnouncementForRetry) {
    ScriptedSwarm swarm;
    auto client = make_client(swarm);
    const auto manifest = make_manifest();
    const auto identity = make_identity();
    auto verifier = verified_verifier(manifest);
    MediaAccessRegistry access;
    ASSERT_TRUE(access.grant(identity, {"content-a", true, false, true, kExpiry}));

    PartialShareManager manager(*client);
    ASSERT_TRUE(manager.announce_range(manifest, 0, identity, verifier,
                                       access, kNow).ok());
    swarm.reject_retract = true;
    EXPECT_FALSE(manager.retract_range("content-a", 1, 0));
    EXPECT_EQ(manager.retraction_failure_count(), 1u);
    EXPECT_EQ(manager.active_ranges().size(), 1u);
    EXPECT_EQ(manager.retracted_count(), 0u);

    swarm.reject_retract = false;
    EXPECT_TRUE(manager.retract_range("content-a", 1, 0));
    EXPECT_EQ(manager.retracted_count(), 1u);
    EXPECT_TRUE(manager.active_ranges().empty());
}

} // namespace falcon::media
