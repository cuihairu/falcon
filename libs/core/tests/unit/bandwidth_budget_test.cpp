#include <falcon/bandwidth_budget.hpp>

#include <atomic>
#include <cstdint>
#include <gtest/gtest.h>
#include <memory>

TEST(BandwidthBudgetTest, EnforcesConfiguredRateAndCapsBurstWithSimulatedClock)
{
    auto now = falcon::BandwidthBudget::Clock::time_point{};
    falcon::BandwidthBudget budget(10, 10, [&] { return now; });

    EXPECT_TRUE(budget.try_consume(10));
    EXPECT_FALSE(budget.try_consume(1));
    now += std::chrono::milliseconds(100);
    EXPECT_TRUE(budget.try_consume(1));
    EXPECT_FALSE(budget.try_consume(1));

    now += std::chrono::seconds(5);
    EXPECT_EQ(budget.available_tokens(), 10u); // refill never exceeds burst
    EXPECT_TRUE(budget.try_consume(10));
    EXPECT_FALSE(budget.try_consume(11)); // callers split reads to burst-sized chunks
    EXPECT_EQ(budget.consumed_bytes(), 21u);
}

TEST(BandwidthBudgetTest, ConcurrentSessionsShareOneGlobalBurstPool)
{
    auto now = falcon::BandwidthBudget::Clock::time_point{};
    auto engine_budget = std::make_shared<falcon::BandwidthBudget>(20, 12,
        [&] { return now; });
    const auto session_a = engine_budget;
    const auto session_b = engine_budget;

    EXPECT_TRUE(session_a->try_consume(7));
    EXPECT_TRUE(session_b->try_consume(5));
    EXPECT_FALSE(session_a->try_consume(1));
    now += std::chrono::milliseconds(500);
    EXPECT_TRUE(session_b->try_consume(10));
    EXPECT_EQ(engine_budget->consumed_bytes(), 22u);
}

TEST(BandwidthBudgetTest, ChargesRetransmissionsButProgressCountsUniqueBytes)
{
    falcon::BandwidthBudget budget(100, 100);
    falcon::Bytes effective_progress = 0;

    ASSERT_TRUE(budget.try_consume(40)); // first response attempt
    effective_progress += 40;
    ASSERT_TRUE(budget.try_consume(40)); // retry consumes wire bandwidth again

    EXPECT_EQ(budget.consumed_bytes(), 80u);
    EXPECT_EQ(effective_progress, 40u);
}

TEST(BandwidthBudgetTest, UnlimitedRateStillAccountsNetworkBytes)
{
    falcon::BandwidthBudget budget(0, 1);
    EXPECT_TRUE(budget.try_consume(1024));
    EXPECT_EQ(budget.consumed_bytes(), 1024u);
}

TEST(BandwidthBudgetTest, BlockingConsumeAcceptsPayloadLargerThanBurst)
{
    auto ticks = std::make_shared<std::atomic<std::int64_t>>(0);
    falcon::BandwidthBudget budget(10, 4, [ticks] {
        const auto tick = ticks->fetch_add(1);
        return falcon::BandwidthBudget::Clock::time_point(std::chrono::seconds(tick));
    });

    EXPECT_TRUE(budget.consume(10, std::chrono::milliseconds(100)));
    EXPECT_EQ(budget.consumed_bytes(), 10u);
}
