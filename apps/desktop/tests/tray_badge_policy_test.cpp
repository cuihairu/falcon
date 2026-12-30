/**
 * @file tray_badge_policy_test.cpp
 * @brief UI-UX-007 Qt-free tray badge geometry and summary policy tests
 */
#include <services/tray_badge_policy.hpp>

#include <gtest/gtest.h>

using namespace falcon::desktop::tray_badge_policy;

TEST(TrayBadgePolicyTest, InsetBadgeFitsEveryTraySize)
{
    const auto geo = geometry();
    EXPECT_NEAR(geo.center_ratio, 22.0 / 32.0, 1e-9);
    EXPECT_NEAR(geo.radius_ratio, 9.0 / 32.0, 1e-9);
    EXPECT_NEAR(geo.ring_width_ratio, 2.0 / 32.0, 1e-9);
    for (int size : {16, 20, 24, 32, 64, 128}) {
        EXPECT_TRUE(fits_inside(size)) << size;
    }
    Geometry clipped = geo;
    clipped.center_ratio = 0.86;
    clipped.radius_ratio = 0.205;
    EXPECT_FALSE(fits_inside(16, clipped)) << "旧几何必须被判为越界";
    EXPECT_FALSE(fits_inside(0));
}

TEST(TrayBadgePolicyTest, SummaryMatchesPrototypeFourStates)
{
    EXPECT_EQ(summary(State::Idle, 0, ""), "空闲 · 暂无下载任务");
    EXPECT_EQ(summary(State::Downloading, 2, "22.8 MB/s"), "2 个任务下载中 · 22.8 MB/s");
    EXPECT_EQ(summary(State::Paused, 2, ""), "2 个任务已暂停");
    EXPECT_EQ(summary(State::Completed, 2, ""), "2 个任务已完成");
    EXPECT_EQ(summary(State::Downloading, -1, ""), "0 个任务下载中 · 0 B/s");
}
