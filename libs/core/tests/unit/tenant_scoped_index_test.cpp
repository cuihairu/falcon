/**
 * @file tenant_scoped_index_test.cpp
 * @brief SDK-015 tenant/app/swarm index isolation tests
 */

#include <falcon/tenant_scoped_index.hpp>

#include <gtest/gtest.h>

#include <string>

namespace falcon {
namespace {

constexpr const char* kSharedDigest =
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";

TenantScope scope(const std::string& tenant, const std::string& app,
                  const std::string& swarm) {
    return TenantScope{tenant, app, swarm};
}

IndexedNode make_node(const std::string& id, const std::string& digest,
                      std::uint64_t expires = 2000) {
    IndexedNode node;
    node.node_id = id;
    node.endpoint = "https://" + id + ".example";
    node.digest_hex = digest;
    node.expires_at_epoch = expires;
    node.revision = 1;
    return node;
}

IndexedResource make_resource(const std::string& id,
                              const std::string& digest) {
    IndexedResource resource;
    resource.resource_id = id;
    resource.content_id = "content-" + id;
    resource.digest_hex = digest;
    resource.size_bytes = 4096;
    resource.revision = 1;
    return resource;
}

TEST(TenantScopedIndexTest, IdenticalDigestNeverCrossesTenantAppOrSwarm) {
    TenantScopedIndex index;
    std::string error;
    const auto a = scope("tenant-a", "app-1", "swarm-1");
    const auto b = scope("tenant-b", "app-1", "swarm-1");
    const auto c = scope("tenant-a", "app-2", "swarm-1");
    const auto d = scope("tenant-a", "app-1", "swarm-2");
    const auto outsider = scope("tenant-c", "app-9", "swarm-9");

    ASSERT_TRUE(index.register_node(a, make_node("node-a", kSharedDigest), error));
    ASSERT_TRUE(index.publish_resource(a, make_resource("res-a", kSharedDigest), error));
    ASSERT_TRUE(index.register_node(b, make_node("node-b", kSharedDigest), error));
    ASSERT_TRUE(index.publish_resource(b, make_resource("res-b", kSharedDigest), error));
    ASSERT_TRUE(index.register_node(c, make_node("node-c", kSharedDigest), error));
    ASSERT_TRUE(index.register_node(d, make_node("node-d", kSharedDigest), error));

    const auto nodes_a = index.query_nodes(a, kSharedDigest, 1000);
    ASSERT_EQ(nodes_a.size(), 1u);
    EXPECT_EQ(nodes_a[0].node_id, "node-a");
    const auto resources_a = index.query_resources(a, kSharedDigest);
    ASSERT_EQ(resources_a.size(), 1u);
    EXPECT_EQ(resources_a[0].resource_id, "res-a");

    EXPECT_EQ(index.query_nodes(b, kSharedDigest, 1000).size(), 1u);
    EXPECT_EQ(index.query_nodes(b, kSharedDigest, 1000)[0].node_id, "node-b");
    EXPECT_EQ(index.query_resources(b, kSharedDigest)[0].resource_id, "res-b");
    EXPECT_EQ(index.query_nodes(c, kSharedDigest, 1000)[0].node_id, "node-c");
    EXPECT_EQ(index.query_nodes(d, kSharedDigest, 1000)[0].node_id, "node-d");

    EXPECT_TRUE(index.query_nodes(outsider, kSharedDigest, 1000).empty());
    EXPECT_TRUE(index.query_resources(outsider, kSharedDigest).empty());
    EXPECT_FALSE(index.hit(outsider, kSharedDigest, 1000));
    EXPECT_TRUE(index.hit(a, kSharedDigest, 1000));
}

TEST(TenantScopedIndexTest, NodeCannotBeBoundToTwoScopes) {
    TenantScopedIndex index;
    std::string error;
    const auto a = scope("tenant-a", "app-1", "swarm-1");
    const auto b = scope("tenant-b", "app-1", "swarm-1");
    ASSERT_TRUE(index.register_node(a, make_node("shared-node", kSharedDigest), error));
    EXPECT_FALSE(index.register_node(b, make_node("shared-node", kSharedDigest), error));
    EXPECT_EQ(error, "node_scope_conflict");
    EXPECT_TRUE(index.node_bound_to_scope("shared-node", a));
    EXPECT_FALSE(index.node_bound_to_scope("shared-node", b));
    EXPECT_EQ(index.query_nodes(a, kSharedDigest, 1000).size(), 1u);
    EXPECT_TRUE(index.query_nodes(b, kSharedDigest, 1000).empty());
}

TEST(TenantScopedIndexTest, ExpiredNodesAreHiddenAndPrunedPerScope) {
    TenantScopedIndex index;
    std::string error;
    const auto a = scope("tenant-a", "app-1", "swarm-1");
    const auto b = scope("tenant-b", "app-1", "swarm-1");
    ASSERT_TRUE(index.register_node(a, make_node("short", kSharedDigest, 1500), error));
    ASSERT_TRUE(index.register_node(b, make_node("long", kSharedDigest, 5000), error));
    EXPECT_EQ(index.query_nodes(a, kSharedDigest, 1500).size(), 0u);
    EXPECT_FALSE(index.hit(a, kSharedDigest, 1500));
    EXPECT_EQ(index.query_nodes(b, kSharedDigest, 1500).size(), 1u);
    EXPECT_EQ(index.prune_expired_nodes(1500), 1u);
    EXPECT_EQ(index.node_count(), 1u);
    EXPECT_EQ(index.query_nodes(b, kSharedDigest, 1500)[0].node_id, "long");
}

TEST(TenantScopedIndexTest, RevokeAndUnregisterOnlyAffectOwnScope) {
    TenantScopedIndex index;
    std::string error;
    const auto a = scope("tenant-a", "app-1", "swarm-1");
    const auto b = scope("tenant-b", "app-1", "swarm-1");
    ASSERT_TRUE(index.register_node(a, make_node("node-a", kSharedDigest), error));
    ASSERT_TRUE(index.register_node(b, make_node("node-b", kSharedDigest), error));
    ASSERT_TRUE(index.publish_resource(a, make_resource("res-a", kSharedDigest), error));
    ASSERT_TRUE(index.publish_resource(b, make_resource("res-b", kSharedDigest), error));

    EXPECT_TRUE(index.unregister_node(a, "node-a", error)) << error;
    EXPECT_FALSE(index.unregister_node(a, "node-b", error));
    EXPECT_EQ(error, "unknown_node");
    EXPECT_TRUE(index.unregister_node(b, "node-b", error)) << error;
    // Node b was unregistered above; check resources remain scope-isolated.
    EXPECT_TRUE(index.revoke_resource(a, "res-a", error)) << error;
    EXPECT_FALSE(index.revoke_resource(a, "res-b", error));
    EXPECT_EQ(error, "unknown_resource");
    EXPECT_FALSE(index.hit(a, kSharedDigest, 1000));
    EXPECT_EQ(index.query_resources(b, kSharedDigest).size(), 1u);
    EXPECT_EQ(index.query_resources(b, kSharedDigest)[0].resource_id, "res-b");
}

TEST(TenantScopedIndexTest, InvalidScopeAndRecordsAreRejected) {
    TenantScopedIndex index;
    std::string error;
    const auto a = scope("tenant-a", "app-1", "swarm-1");
    EXPECT_FALSE(valid_tenant_scope(scope("", "app-1", "swarm-1")));
    EXPECT_FALSE(valid_tenant_scope(scope("tenant-a", "", "swarm-1")));
    EXPECT_FALSE(valid_tenant_scope(scope("tenant-a", "app-1", "")));
    EXPECT_FALSE(index.register_node(scope("", "app-1", "swarm-1"),
                                     make_node("n1", kSharedDigest), error));
    EXPECT_EQ(error, "invalid_tenant_scope");
    EXPECT_FALSE(index.register_node(a, make_node("", kSharedDigest), error));
    EXPECT_EQ(error, "invalid_node");
    EXPECT_FALSE(index.register_node(a, make_node("n1", "not-hex"), error));
    EXPECT_EQ(error, "invalid_node");
    EXPECT_FALSE(index.publish_resource(a, make_resource("r1", "zz"), error));
    EXPECT_EQ(error, "invalid_resource");
    EXPECT_EQ(index.node_count(), 0u);
    EXPECT_EQ(index.resource_count(), 0u);
}

TEST(TenantScopedIndexTest, DelimiterInIdsCannotForgeAnotherScope) {
    const auto left = scope("a|b", "c", "d");
    const auto right = scope("a", "b|c", "d");
    EXPECT_NE(encode_tenant_scope(left), encode_tenant_scope(right));
    EXPECT_FALSE(same_tenant_scope(left, right));

    TenantScopedIndex index;
    std::string error;
    ASSERT_TRUE(index.register_node(left, make_node("node-left", kSharedDigest), error));
    EXPECT_TRUE(index.query_nodes(right, kSharedDigest, 1000).empty());
    EXPECT_FALSE(index.hit(right, kSharedDigest, 1000));
}

TEST(TenantScopedIndexTest, DigestUpdateMovesEntryWithinSameScopeOnly) {
    TenantScopedIndex index;
    std::string error;
    const auto a = scope("tenant-a", "app-1", "swarm-1");
    const std::string digest_b =
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    ASSERT_TRUE(index.register_node(a, make_node("node-1", kSharedDigest), error));
    ASSERT_TRUE(index.register_node(a, make_node("node-1", digest_b), error)) << error;
    ASSERT_TRUE(index.publish_resource(a, make_resource("res-1", kSharedDigest), error));
    ASSERT_TRUE(index.publish_resource(a, make_resource("res-1", digest_b), error)) << error;
    EXPECT_TRUE(index.query_nodes(a, kSharedDigest, 1000).empty());
    EXPECT_EQ(index.query_nodes(a, digest_b, 1000).size(), 1u);
    EXPECT_TRUE(index.query_resources(a, kSharedDigest).empty());
    EXPECT_EQ(index.query_resources(a, digest_b).size(), 1u);
    EXPECT_EQ(index.node_count(), 1u);
    EXPECT_EQ(index.resource_count(), 1u);
}

TEST(TenantScopedIndexTest, SameScopePredicateAndInvalidScopeErrors) {
    const TenantScope a{"tenant-a", "app-1", "swarm-1"};
    const TenantScope b{"tenant-a", "app-1", "swarm-2"};
    EXPECT_TRUE(same_tenant_scope(a, a));
    EXPECT_FALSE(same_tenant_scope(a, b));

    TenantScopedIndex index;
    std::string error;
    EXPECT_FALSE(index.unregister_node({}, "node-1", error));
    EXPECT_EQ(error, "invalid_tenant_scope");
    EXPECT_FALSE(index.publish_resource({}, make_resource("r1", kSharedDigest), error));
    EXPECT_EQ(error, "invalid_tenant_scope");
    EXPECT_FALSE(index.revoke_resource({}, "r1", error));
    EXPECT_EQ(error, "invalid_tenant_scope");
}

} // namespace
} // namespace falcon
