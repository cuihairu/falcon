/**
 * @file settings_navigation_policy_test.cpp
 * @brief UI-UX-004 Qt-free six-group / 16-entry settings index tests
 */
#include <services/settings_navigation_policy.hpp>

#include <gtest/gtest.h>

#include <set>

using namespace falcon::desktop::settings_navigation_policy;

TEST(SettingsNavigationPolicyTest, IndexHasSixGroupsAndSixteenUniqueEntries)
{
    EXPECT_EQ(groups().size(), 6u);
    EXPECT_EQ(entries().size(), 16u);
    EXPECT_TRUE(validate_index());
    std::set<std::string> groups_seen;
    for (const auto& entry : entries()) groups_seen.insert(entry.group);
    EXPECT_EQ(groups_seen.size(), 6u);
}

TEST(SettingsNavigationPolicyTest, EveryEntryResolvesAndIsSearchable)
{
    for (const auto& entry : entries()) {
        Entry resolved;
        EXPECT_TRUE(resolve(entry.title, &resolved));
        EXPECT_EQ(resolved.anchor, entry.anchor);
        EXPECT_TRUE(resolve(display_label(entry), &resolved));
        const auto hits = filter(entry.title);
        bool found = false;
        for (const auto& hit : hits) found |= hit.anchor == entry.anchor;
        EXPECT_TRUE(found) << entry.title;
    }
    EXPECT_FALSE(resolve("不存在的设置页面"));
    EXPECT_TRUE(filter("").size() == 16u);
}

TEST(SettingsNavigationPolicyTest, SearchMatchesGroupAndDisplayLabel)
{
    const auto hits = filter("系统集成");
    EXPECT_EQ(hits.size(), 3u);
    EXPECT_TRUE(resolve("应用 / 软件更新"));
    EXPECT_FALSE(resolve("软件更新渠道"));
}

TEST(SettingsNavigationPolicyTest, ValidateIndexRejectsDuplicatesAndUnknownGroups)
{
    auto bad = entries();
    bad[1].anchor = bad[0].anchor;
    EXPECT_FALSE(validate_index(bad));
    bad = entries();
    bad[0].group = "未知分组";
    EXPECT_FALSE(validate_index(bad));
    EXPECT_FALSE(validate_index({}));
}
