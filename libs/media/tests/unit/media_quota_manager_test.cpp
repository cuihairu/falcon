/**
 * @file media_quota_manager_test.cpp
 * @brief MED-014 quota, offline pinning and eviction tests
 */

#include <falcon/media/media_quota_manager.hpp>

#include <gtest/gtest.h>

#include <string>

namespace falcon {
namespace {

TEST(MediaQuotaManagerTest, ReserveTracksUsedAndAvailableBytes) {
    MediaQuotaManager quota(1024);
    const auto first = quota.reserve("chunk-1", 400);
    ASSERT_TRUE(first.granted) << media_quota_decision_name(first.decision);
    EXPECT_EQ(first.decision, MediaQuotaDecision::Ok);
    EXPECT_EQ(quota.used_bytes(), 400u);
    EXPECT_EQ(first.available_bytes, 624u);
    const auto second = quota.reserve("chunk-2", 624);
    ASSERT_TRUE(second.granted);
    EXPECT_EQ(quota.used_bytes(), 1024u);
    EXPECT_EQ(second.available_bytes, 0u);
    EXPECT_EQ(quota.allocation_count(), 2u);
}

TEST(MediaQuotaManagerTest, InsufficientSpaceReturnsExplicitZeroSideEffectDecision) {
    MediaQuotaManager quota(1000);
    ASSERT_TRUE(quota.reserve("pinned", 700, true).granted);
    ASSERT_TRUE(quota.reserve("unpinned", 200).granted);
    const auto denied = quota.reserve("new", 400);
    EXPECT_FALSE(denied.granted);
    EXPECT_EQ(denied.decision, MediaQuotaDecision::InsufficientSpace);
    EXPECT_EQ(denied.required_bytes, 400u);
    EXPECT_EQ(denied.available_bytes, 100u);
    EXPECT_EQ(denied.pinned_bytes, 700u);
    EXPECT_TRUE(denied.evicted_owners.empty());
    EXPECT_EQ(quota.used_bytes(), 900u);
    EXPECT_EQ(quota.allocation_count(), 2u);
    EXPECT_TRUE(quota.contains("unpinned"));
    EXPECT_STREQ(media_quota_decision_name(denied.decision),
                 "insufficient_space");
}

TEST(MediaQuotaManagerTest, EvictsLeastRecentlyUsedUnpinnedAllocations) {
    MediaQuotaManager quota(1000);
    ASSERT_TRUE(quota.reserve("a", 400).granted);
    ASSERT_TRUE(quota.reserve("b", 300).granted);
    ASSERT_TRUE(quota.touch("a"));
    const auto c = quota.reserve("c", 500);
    ASSERT_TRUE(c.granted) << media_quota_decision_name(c.decision);
    ASSERT_EQ(c.evicted_owners.size(), 1u);
    EXPECT_EQ(c.evicted_owners[0], "b");
    EXPECT_FALSE(quota.contains("b"));
    EXPECT_TRUE(quota.contains("a"));
    EXPECT_TRUE(quota.contains("c"));
    EXPECT_EQ(quota.used_bytes(), 900u);
}

TEST(MediaQuotaManagerTest, OfflinePinnedEntriesSurviveEvictionAndReportBlocking) {
    MediaQuotaManager quota(1000);
    ASSERT_TRUE(quota.reserve("offline", 600, true).granted);
    ASSERT_TRUE(quota.reserve("stream", 300).granted);
    const auto next = quota.reserve("next", 200);
    ASSERT_TRUE(next.granted);
    ASSERT_EQ(next.evicted_owners.size(), 1u);
    EXPECT_EQ(next.evicted_owners[0], "stream");
    EXPECT_TRUE(quota.contains("offline"));
    EXPECT_EQ(quota.pinned_bytes(), 600u);
    const auto denied = quota.reserve("too-large", 500);
    EXPECT_FALSE(denied.granted);
    EXPECT_EQ(denied.decision, MediaQuotaDecision::InsufficientSpace);
    EXPECT_EQ(denied.pinned_bytes, 600u);
    EXPECT_TRUE(quota.contains("offline"));
}

TEST(MediaQuotaManagerTest, UnpinAllowsEvictionAndReleaseFreesSpace) {
    MediaQuotaManager quota(1000);
    ASSERT_TRUE(quota.reserve("offline", 800, true).granted);
    EXPECT_FALSE(quota.reserve("new", 300).granted);
    ASSERT_TRUE(quota.unpin("offline"));
    EXPECT_EQ(quota.pinned_bytes(), 0u);
    const auto admitted = quota.reserve("new", 300);
    ASSERT_TRUE(admitted.granted);
    EXPECT_EQ(admitted.evicted_owners.size(), 1u);
    EXPECT_EQ(admitted.evicted_owners[0], "offline");
    EXPECT_TRUE(quota.release("new"));
    EXPECT_EQ(quota.used_bytes(), 0u);
    EXPECT_EQ(quota.allocation_count(), 0u);
    EXPECT_FALSE(quota.release("new"));
}

TEST(MediaQuotaManagerTest, InvalidReservationsNeverMutateState) {
    MediaQuotaManager quota(500);
    EXPECT_EQ(quota.reserve("", 100).decision, MediaQuotaDecision::InvalidRequest);
    EXPECT_EQ(quota.reserve("zero", 0).decision, MediaQuotaDecision::InvalidRequest);
    EXPECT_EQ(quota.reserve("huge", 501).decision, MediaQuotaDecision::InvalidRequest);
    ASSERT_TRUE(quota.reserve("ok", 200).granted);
    EXPECT_EQ(quota.reserve("ok", 100).decision, MediaQuotaDecision::InvalidRequest);
    EXPECT_EQ(quota.used_bytes(), 200u);
    EXPECT_EQ(quota.allocation_count(), 1u);
    EXPECT_FALSE(quota.pin("missing"));
    EXPECT_FALSE(quota.unpin("missing"));
    EXPECT_FALSE(quota.touch("missing"));
}

TEST(MediaQuotaManagerTest, ExplicitEvictLruProtectsPinnedEntries) {
    MediaQuotaManager quota(1000);
    ASSERT_TRUE(quota.reserve("p", 300, true).granted);
    ASSERT_TRUE(quota.reserve("lru-1", 200).granted);
    ASSERT_TRUE(quota.reserve("lru-2", 200).granted);
    ASSERT_TRUE(quota.reserve("lru-3", 200).granted);
    const auto evicted = quota.evict_lru(300);
    ASSERT_EQ(evicted.size(), 3u);
    EXPECT_EQ(evicted[0], "lru-1");
    EXPECT_EQ(evicted[1], "lru-2");
    EXPECT_EQ(evicted[2], "lru-3");
    EXPECT_EQ(quota.used_bytes(), 300u);
    EXPECT_TRUE(quota.contains("p"));
}

TEST(MediaQuotaManagerTest, CapacityShrinkHonorsPinnedFloor) {
    MediaQuotaManager quota(1000);
    ASSERT_TRUE(quota.reserve("offline", 600, true).granted);
    ASSERT_TRUE(quota.reserve("cache", 300).granted);
    std::string error;
    EXPECT_FALSE(quota.set_capacity(500, error));
    EXPECT_EQ(error, "pinned_limit_exceeded");
    EXPECT_EQ(quota.capacity_bytes(), 1000u);
    EXPECT_TRUE(quota.set_capacity(650, error)) << error;
    EXPECT_FALSE(quota.contains("cache"));
    EXPECT_TRUE(quota.contains("offline"));
    EXPECT_EQ(quota.used_bytes(), 600u);
    EXPECT_EQ(quota.capacity_bytes(), 650u);
}

} // namespace
} // namespace falcon
