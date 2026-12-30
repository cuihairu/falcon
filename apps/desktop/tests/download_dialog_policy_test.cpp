/**
 * @file download_dialog_policy_test.cpp
 * @brief UI-UX-005 Qt-free advanced options and verification state policy tests
 */
#include <services/download_dialog_policy.hpp>

#include <gtest/gtest.h>

using namespace falcon::desktop::download_dialog_policy;

TEST(DownloadDialogPolicyTest, ChangedCountCountsOnlyRealAdvancedEdits)
{
    AdvancedOptions baseline;
    EXPECT_EQ(changed_count(baseline), 0);
    EXPECT_EQ(advanced_toggle_label(0), "高级选项");

    AdvancedOptions one = baseline;
    one.connections = 8;
    EXPECT_EQ(changed_count(one), 1);
    EXPECT_EQ(advanced_toggle_label(1), "高级选项 · 已改 1 项");

    AdvancedOptions three = one;
    three.seed_ratio = 0.5;
    three.referrer = "https://example.com/";
    EXPECT_EQ(changed_count(three), 3);
    EXPECT_EQ(advanced_toggle_label(3), "高级选项 · 已改 3 项");

    // 相对调用方提供的默认值比较，宿主预填不被算作用户改动
    EXPECT_EQ(changed_count(three, three), 0);
}

TEST(DownloadDialogPolicyTest, VerificationStatesDistinguishUnsetMetadataAndFailure)
{
    EXPECT_EQ(verification_state(false, true, ""), VerificationState::Unset);
    EXPECT_EQ(verification_label(VerificationState::Unset), "未设置校验");
    EXPECT_EQ(verification_state(false, false, ""), VerificationState::AwaitingMetadata);
    EXPECT_EQ(verification_label(VerificationState::AwaitingMetadata), "等待元数据");
    EXPECT_EQ(verification_state(true, true, "in_progress"), VerificationState::Verifying);
    EXPECT_EQ(verification_state(true, true, "passed"), VerificationState::Passed);
    EXPECT_EQ(verification_state(true, true, "failed"), VerificationState::Failed);
    EXPECT_EQ(verification_label(VerificationState::Failed), "失败");
}
