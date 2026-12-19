// DLC-070：Falcon::connects 独立构建入口的生命周期与依赖隔离回归。
#include <falcon/connects/connects.hpp>

#include <gtest/gtest.h>

namespace connects = falcon::connects;

TEST(ConnectsLifecycleTest, InitShutdownIsIdempotent) {
    // 每个用例在干净状态起步；gtest 顺序执行本文件内的用例。
    ASSERT_FALSE(connects::is_initialized());
    EXPECT_EQ(connects::shutdown(), connects::ShutdownStatus::NotInitialized);

    EXPECT_EQ(connects::initialize(), connects::InitStatus::Ok);
    EXPECT_TRUE(connects::is_initialized());
    EXPECT_EQ(connects::initialize(), connects::InitStatus::AlreadyInitialized);
    EXPECT_TRUE(connects::is_initialized());

    EXPECT_EQ(connects::shutdown(), connects::ShutdownStatus::Ok);
    EXPECT_FALSE(connects::is_initialized());
    EXPECT_EQ(connects::shutdown(), connects::ShutdownStatus::NotInitialized);
}

TEST(ConnectsLifecycleTest, ReinitializeAfterShutdown) {
    ASSERT_FALSE(connects::is_initialized());
    ASSERT_EQ(connects::initialize(), connects::InitStatus::Ok);
    ASSERT_EQ(connects::shutdown(), connects::ShutdownStatus::Ok);
    EXPECT_EQ(connects::initialize(), connects::InitStatus::Ok);
    EXPECT_EQ(connects::shutdown(), connects::ShutdownStatus::Ok);
}
