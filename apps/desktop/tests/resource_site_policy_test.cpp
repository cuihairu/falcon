/**
 * @file resource_site_policy_test.cpp
 * @brief UI-UX-002 Qt-free resource site summary, feedback and candidate consent tests
 */

#include "services/resource_site_policy.hpp"

#include <gtest/gtest.h>

#include <string>

namespace falcon::desktop::resource_site_policy {
namespace {

CatalogEngine engine(const std::string& name, bool enabled)
{
    CatalogEngine item;
    item.name = name;
    item.base_url = "https://" + name + ".example.invalid";
    item.enabled = enabled;
    item.weight = 0.9;
    item.selectors["title"] = "a.title";
    return item;
}

TEST(ResourceSitePolicyTest, SummaryDistinguishesReadFailureEmptyAllDisabledAndPartial) {
    const auto read_error = make_summary(false, {engine("alpha", true)});
    EXPECT_EQ(read_error.state, ConfigState::ReadError);
    EXPECT_EQ(read_error.enabled, 0u);
    EXPECT_FALSE(read_error.title.empty());
    EXPECT_EQ(read_error.action_label, "重试读取");

    const auto empty = make_summary(true, {});
    EXPECT_EQ(empty.state, ConfigState::Empty);
    EXPECT_EQ(empty.title, "尚未添加资源站");

    const auto all_disabled = make_summary(true, {engine("alpha", false),
                                                  engine("beta", false)});
    EXPECT_EQ(all_disabled.state, ConfigState::AllDisabled);
    EXPECT_EQ(all_disabled.total, 2u);
    EXPECT_EQ(all_disabled.enabled, 0u);
    EXPECT_EQ(all_disabled.action_label, "管理并启用");

    const auto partial = make_summary(true, {engine("zeta", true),
                                             engine("alpha", true),
                                             engine("beta", false)});
    EXPECT_EQ(partial.state, ConfigState::PartialEnabled);
    EXPECT_EQ(partial.enabled, 2u);
    EXPECT_EQ(partial.enabled_names, (std::vector<std::string>{"alpha", "zeta"}));
}

TEST(ResourceSitePolicyTest, ToggleFailureRollsBackAndOffersRetry) {
    const auto saved = toggle_feedback(true, true, "alpha");
    EXPECT_TRUE(saved.keep_desired);
    EXPECT_FALSE(saved.allow_retry);
    EXPECT_NE(saved.message.find("alpha"), std::string::npos);
    EXPECT_NE(saved.message.find("自动保存"), std::string::npos);

    const auto failed = toggle_feedback(false, true, "alpha");
    EXPECT_FALSE(failed.keep_desired);
    EXPECT_TRUE(failed.allow_retry);
    EXPECT_NE(failed.message.find("已恢复"), std::string::npos);
    EXPECT_NE(failed.message.find("重试"), std::string::npos);
}

TEST(ResourceSitePolicyTest, CandidateRequiresConsentAndStartsDisabled) {
    const CandidateSite candidate{
        "example-preset", "https://example.invalid", "/search",
        "仅用于搜索演示", "example.invalid"};
    EXPECT_NE(candidate_label(candidate).find("example.invalid"), std::string::npos);
    EXPECT_NE(candidate_label(candidate).find("仅用于搜索演示"), std::string::npos);
    const auto confirmation = candidate_confirmation(candidate);
    EXPECT_NE(confirmation.find("不会自动联网"), std::string::npos);
    EXPECT_NE(confirmation.find("example.invalid"), std::string::npos);
    const auto converted = candidate_to_engine(candidate);
    EXPECT_FALSE(converted.enabled);
    EXPECT_EQ(converted.name, candidate.name);
    EXPECT_EQ(converted.base_url, candidate.base_url);
    EXPECT_EQ(converted.search_path, candidate.search_path);
    EXPECT_STREQ(enabled_label(true), "已启用");
    EXPECT_STREQ(enabled_label(false), "已关闭");
}

} // namespace
} // namespace falcon::desktop::resource_site_policy
