/**
 * @file upload_empty_policy_test.cpp
 * @brief UI-UX-008 Qt-free upload empty state policy tests
 */
#include <services/upload_empty_policy.hpp>

#include <gtest/gtest.h>

using namespace falcon::desktop::upload_empty_policy;

TEST(UploadEmptyPolicyTest, DistinguishesEmptyQueueHistoryAndFilteredNoMatch)
{
    const auto upload = make_state(false, false);
    EXPECT_EQ(upload.kind, EmptyKind::UploadEmpty);
    EXPECT_EQ(upload.primary_action, "选择文件做种");
    EXPECT_EQ(upload.secondary_action, "查看上传历史");
    EXPECT_TRUE(upload.show_primary);
    EXPECT_TRUE(upload.show_secondary);
    EXPECT_FALSE(upload.show_filters);

    const auto history = make_state(true, false);
    EXPECT_EQ(history.kind, EmptyKind::HistoryEmpty);
    EXPECT_EQ(history.primary_action, "查看上传任务");
    EXPECT_TRUE(history.show_primary);
    EXPECT_FALSE(history.show_secondary);
    EXPECT_FALSE(history.show_filters);

    const auto filtered = make_state(false, true);
    EXPECT_EQ(filtered.kind, EmptyKind::FilteredNoMatch);
    EXPECT_TRUE(filtered.show_filters);
    EXPECT_FALSE(filtered.show_primary);
}

TEST(UploadEmptyPolicyTest, SeedCandidatesRequireCompletedBtTask)
{
    EXPECT_TRUE(is_bt_seed_candidate("magnet:?xt=urn:btih:abc", true, false));
    EXPECT_TRUE(is_bt_seed_candidate("bt://example", true, false));
    EXPECT_TRUE(is_bt_seed_candidate("http://example/a.zip", true, true));
    EXPECT_FALSE(is_bt_seed_candidate("http://example/a.zip", true, false));
    EXPECT_FALSE(is_bt_seed_candidate("magnet:?xt=urn:btih:abc", false, true));
}
