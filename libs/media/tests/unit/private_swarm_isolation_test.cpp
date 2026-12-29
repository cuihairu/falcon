/**
 * @file private_swarm_isolation_test.cpp
 * @brief MED-023 private Swarm multi-app same-digest isolation tests
 */

#include <falcon/media/private_swarm_isolation.hpp>

#include <gtest/gtest.h>

#include <map>
#include <string>
#include <vector>

namespace falcon::media {
namespace {

constexpr std::uint64_t kNow = 1000;
constexpr std::uint64_t kExpiry = 5000;
constexpr char kDigest[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

struct SwarmFixture {
    std::map<std::pair<std::string, ContentVersion>, ContentManifest> manifests;
    MediaAccessRegistry access;

    SwarmFixture() {
        for (const auto& cid : {"content-app-a", "content-app-b"}) {
            ContentManifest m;
            m.issuer = "issuer";
            m.content_id = cid;
            m.version = 1;
            m.total_size = 2048;
            m.expires_at_epoch = kExpiry;
            ContentChunk c;
            c.index = 0;
            c.offset = 0;
            c.length = 2048;
            c.sha256 = std::string(64, 'c');
            m.chunks.push_back(c);
            manifests[{cid, 1}] = m;
            MediaGrant grant;
            grant.content_id = cid;
            grant.may_read = true;
            grant.may_share_to_swarm = true;
            grant.expires_at_epoch = kExpiry;
            const std::string app = std::string(cid).substr(8);  // "app-a" / "app-b"
            access.grant({"tenant-1", app, app}, grant);
        }
    }

    PrivateSwarmIsolationGate make_gate() {
        return PrivateSwarmIsolationGate(
            access, [this](const std::string& cid, ContentVersion v) {
                const auto it = manifests.find({cid, v});
                return it == manifests.end() ? nullptr : &it->second;
            });
    }

    static PrivateSwarmScope scope(const std::string& tenant = "tenant-1",
                                   const std::string& app = "app-a",
                                   const std::string& swarm = "swarm-1") {
        return {tenant, app, swarm};
    }

    static SwarmChunkAccess chunk_access(const std::string& content_id,
                                         bool authorized = true,
                                         bool verified = true,
                                         std::uint64_t expires = kExpiry) {
        SwarmChunkAccess c;
        c.content_id = content_id;
        c.version = 1;
        c.chunk_index = 0;
        c.sha256 = std::string(64, 'c');
        c.authorized_to_announce = authorized;
        c.locally_verified = verified;
        c.expires_at_epoch = expires;
        return c;
    }

    static PrivateSwarmChunkKey key() {
        return {kDigest, std::string(64, 'c'), 1, 0};
    }
};

TEST(PrivateSwarmIsolationTest, SameDigestIsIsolatedAcrossAppsInSameSwarm) {
    SwarmFixture f;
    auto gate = f.make_gate();
    EXPECT_EQ(gate.announce(f.scope(), "node-a", kDigest,
                            f.chunk_access("content-app-a"), kNow), "ok");
    EXPECT_EQ(gate.announce(f.scope("tenant-1", "app-b"), "node-b", kDigest,
                            f.chunk_access("content-app-b"), kNow), "ok");
    const auto a = gate.resolve(f.scope(), f.key(), kNow);
    const auto b = gate.resolve(f.scope("tenant-1", "app-b"), f.key(), kNow);
    ASSERT_TRUE(a.allowed) << a.reason_code;
    ASSERT_TRUE(b.allowed) << b.reason_code;
    EXPECT_EQ(a.node_id, "node-a");
    EXPECT_EQ(b.node_id, "node-b");
    EXPECT_EQ(a.content_id, "content-app-a");
    EXPECT_EQ(b.content_id, "content-app-b");
    EXPECT_NE(a.isolation_key, b.isolation_key);
    EXPECT_EQ(gate.announcement_count(), 2u);
}

TEST(PrivateSwarmIsolationTest, SameAppWithinScopeSharesVerifiedChunk) {
    SwarmFixture f;
    auto gate = f.make_gate();
    ASSERT_EQ(gate.announce(f.scope(), "node-a1", kDigest,
                            f.chunk_access("content-app-a"), kNow), "ok");
    ASSERT_EQ(gate.announce(f.scope(), "node-a2", kDigest,
                            f.chunk_access("content-app-a"), kNow), "ok");
    const auto decision = gate.resolve(f.scope(), f.key(), kNow);
    ASSERT_TRUE(decision.allowed) << decision.reason_code;
    EXPECT_EQ(decision.node_id, "node-a1");
    EXPECT_EQ(gate.announcement_count(), 2u);
}

TEST(PrivateSwarmIsolationTest, AnnouncementRequiresVerificationAndShareGrant) {
    SwarmFixture f;
    auto gate = f.make_gate();
    EXPECT_EQ(gate.announce(f.scope(), "node-a", kDigest,
                            f.chunk_access("content-app-a", false), kNow),
              "chunk_not_authorized_to_announce");
    EXPECT_EQ(gate.announce(f.scope(), "node-a", kDigest,
                            f.chunk_access("content-app-a", true, false), kNow),
              "chunk_not_authorized_to_announce");
    EXPECT_EQ(gate.announce(f.scope(), "node-a", kDigest,
                            f.chunk_access("content-app-a", true, true, kNow),
                            kNow), "announcement_expired");
    EXPECT_EQ(gate.announce(f.scope(), "node-a", kDigest,
                            f.chunk_access("unknown-content"), kNow),
              "unknown_manifest");
    MediaGrant read_only;
    read_only.content_id = "content-app-a";
    read_only.may_read = true;
    read_only.expires_at_epoch = kExpiry;
    MediaAccessRegistry restricted;
    ASSERT_TRUE(restricted.grant({"tenant-1", "app-a", "app-a"}, read_only));
    PrivateSwarmIsolationGate restricted_gate(
        restricted, [&](const std::string& cid, ContentVersion v) {
            const auto it = f.manifests.find({cid, v});
            return it == f.manifests.end() ? nullptr : &it->second;
        });
    EXPECT_EQ(restricted_gate.announce(f.scope(), "node-a", kDigest,
                                       f.chunk_access("content-app-a"), kNow),
              "share_no_share_grant");
    EXPECT_EQ(gate.announcement_count(), 0u);
}

TEST(PrivateSwarmIsolationTest, NodeCannotBindToTwoAppsInSameTenantSwarm) {
    SwarmFixture f;
    auto gate = f.make_gate();
    ASSERT_EQ(gate.announce(f.scope(), "shared-node", kDigest,
                            f.chunk_access("content-app-a"), kNow), "ok");
    EXPECT_EQ(gate.announce(f.scope("tenant-1", "app-b"), "shared-node", kDigest,
                            f.chunk_access("content-app-b"), kNow),
              "node_app_conflict");
    // Same node in another swarm is a distinct binding.
    EXPECT_EQ(gate.announce(f.scope("tenant-1", "app-b", "swarm-2"),
                            "shared-node", kDigest,
                            f.chunk_access("content-app-b"), kNow), "ok");
    EXPECT_EQ(gate.node_binding_count(), 2u);
}

TEST(PrivateSwarmIsolationTest, ReadGrantRequiredAndRevocationStopsResolution) {
    SwarmFixture f;
    auto gate = f.make_gate();
    ASSERT_EQ(gate.announce(f.scope(), "node-a", kDigest,
                            f.chunk_access("content-app-a"), kNow), "ok");
    EXPECT_EQ(gate.resolve(f.scope("tenant-1", "app-b"), f.key(), kNow).reason_code,
              "no_scoped_source");
    f.access.revoke({"tenant-1", "app-a", "app-a"}, "content-app-a");
    EXPECT_EQ(gate.resolve(f.scope(), f.key(), kNow).reason_code,
              "read_no_matching_grant");
}

TEST(PrivateSwarmIsolationTest, ScopeKeysResistDelimiterInjection) {
    SwarmFixture f;
    auto gate = f.make_gate();
    const auto a = f.scope("tenant|1", "app", "swarm-1");
    const auto b = f.scope("tenant", "1|app", "swarm-1");
    EXPECT_NE(private_swarm_scope_key(a), private_swarm_scope_key(b));
    EXPECT_NE(private_swarm_isolation_key(a, f.key()),
              private_swarm_isolation_key(b, f.key()));
}

TEST(PrivateSwarmIsolationTest, ExpiredAnnouncementAndRevokeNodeRemoveSource) {
    SwarmFixture f;
    auto gate = f.make_gate();
    ASSERT_EQ(gate.announce(f.scope(), "node-a", kDigest,
                            f.chunk_access("content-app-a", true, true, 1500),
                            kNow), "ok");
    ASSERT_TRUE(gate.resolve(f.scope(), f.key(), 1400).allowed);
    EXPECT_EQ(gate.resolve(f.scope(), f.key(), 1500).reason_code,
              "announcement_expired");
    EXPECT_EQ(gate.revoke_node(f.scope(), "node-a"), 1u);
    EXPECT_EQ(gate.resolve(f.scope(), f.key(), 1400).reason_code,
              "no_scoped_source");
    EXPECT_EQ(gate.announcement_count(), 0u);
    EXPECT_EQ(gate.node_binding_count(), 0u);
}

TEST(PrivateSwarmIsolationTest, CrossTenantAndCrossSwarmSameDigestNeverLeak) {
    SwarmFixture f;
    auto gate = f.make_gate();
    ASSERT_EQ(gate.announce(f.scope(), "node-a", kDigest,
                            f.chunk_access("content-app-a"), kNow), "ok");
    EXPECT_EQ(gate.resolve(f.scope("tenant-2"), f.key(), kNow).reason_code,
              "no_scoped_source");
    EXPECT_EQ(gate.resolve(f.scope("tenant-1", "app-a", "swarm-2"),
                           f.key(), kNow).reason_code, "no_scoped_source");
    EXPECT_EQ(gate.resolve(f.scope("tenant-1", "app-b"), f.key(),
                           kNow).reason_code, "no_scoped_source");
}

} // namespace
} // namespace falcon::media
