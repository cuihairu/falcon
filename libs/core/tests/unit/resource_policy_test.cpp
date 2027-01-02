/**
 * @file resource_policy_test.cpp
 * @brief MOB-008 network/power/resource budget policy tests
 */

#include <falcon/resource_policy.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <thread>
#include <vector>

namespace falcon {
namespace {

struct TempJournal {
    std::filesystem::path path;
    explicit TempJournal(const std::string& name)
        : path(std::filesystem::temp_directory_path() /
               ("mob008-" + name + "-" +
                std::to_string(std::chrono::steady_clock::now()
                                   .time_since_epoch()
                                   .count()) +
                "-" + std::to_string(next_id()) + ".journal")) {}
    ~TempJournal() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

private:
    static std::uint64_t next_id() {
        static std::atomic<std::uint64_t> counter{0};
        return ++counter;
    }
};

ResourceState wifi(int battery = 100, bool charging = true) {
    ResourceState state;
    state.network = {true, true, false, false};
    state.power = {battery, charging, false};
    return state;
}

TEST(ResourcePolicyTest, WifiOnlyBlocksMeteredRoamingAndOffline) {
    ResourcePolicyController controller;
    EXPECT_EQ(controller.evaluate(wifi()).reason_code, "wifi_available");
    EXPECT_TRUE(controller.evaluate(wifi()).allow_new_transfers);

    auto metered = wifi();
    metered.network.metered = true;
    const auto metered_decision = controller.evaluate(metered);
    EXPECT_FALSE(metered_decision.allow_new_transfers);
    EXPECT_FALSE(metered_decision.allow_continue_active);
    EXPECT_EQ(metered_decision.reason_code, "metered_blocked");
    EXPECT_EQ(metered_decision.max_flows, 0u);

    auto roaming = wifi();
    roaming.network.roaming = true;
    EXPECT_EQ(controller.evaluate(roaming).reason_code, "roaming_blocked");

    auto offline = wifi();
    offline.network.available = false;
    EXPECT_EQ(controller.evaluate(offline).reason_code, "offline");
}

TEST(ResourcePolicyTest, LowBatteryAndChargingTransitionAdjustsBudgets) {
    ResourcePolicyConfig cfg;
    cfg.wifi_rate = 100000;
    cfg.low_battery_rate = 6400;
    cfg.wifi_flow_limit = 8;
    cfg.low_battery_flow_limit = 1;
    cfg.pending_write_limit = 4096;
    cfg.low_battery_write_limit = 512;
    auto budget = std::make_shared<BandwidthBudget>(cfg.wifi_rate, 1024);
    ResourcePolicyController controller(cfg, budget);

    const auto low = controller.evaluate(wifi(10, false));
    EXPECT_FALSE(low.allow_new_transfers);
    EXPECT_TRUE(low.allow_continue_active);
    EXPECT_EQ(low.reason_code, "low_battery");
    EXPECT_EQ(low.rate_limit, 6400u);
    EXPECT_EQ(low.max_flows, 1u);
    EXPECT_EQ(low.pending_write_limit, 512u);

    const auto applied = controller.apply(wifi(10, false), {});
    EXPECT_TRUE(applied.rate_budget_updated);
    EXPECT_EQ(budget->rate(), 6400u);

    const auto charged = controller.apply(wifi(80, true), {});
    EXPECT_TRUE(charged.decision.allow_new_transfers);
    EXPECT_EQ(charged.decision.reason_code, "wifi_available");
    EXPECT_EQ(charged.decision.max_flows, 8u);
    EXPECT_EQ(charged.decision.pending_write_limit, 4096u);
    EXPECT_EQ(budget->rate(), 100000u);

    auto low_power = wifi(100, true);
    low_power.power.low_power_mode = true;
    EXPECT_EQ(controller.evaluate(low_power).reason_code, "low_battery");
}

TEST(ResourcePolicyTest, RestorationNeverAutoStartsUserPausedTasks) {
    MemoryHostTaskStore store;
    TempJournal journal("pause");
    ExternalTaskLinkStore links(journal.path);
    AppLifecycleController lifecycle(store, links);
    std::string error;
    HostTaskRecord record;
    record.checkpoint.task_id = 401;
    record.checkpoint.status = TaskStatus::Downloading;
    record.generation = 1;
    record.revision = 1;
    record.run_requested = true;
    ASSERT_TRUE(store.save(record, error)) << error;
    HostTaskRecord resumable = record;
    resumable.checkpoint.task_id = 402;
    ASSERT_TRUE(store.save(resumable, error)) << error;
    lifecycle.mark_user_paused(401);

    ResourcePolicyController controller({}, {}, &lifecycle);
    const auto result = controller.apply(wifi(), {401, 402});
    EXPECT_TRUE(result.decision.allow_new_transfers);
    ASSERT_EQ(result.resumed.size(), 1u);
    EXPECT_EQ(result.resumed[0], 402u);
    ASSERT_EQ(result.kept_paused.size(), 1u);
    EXPECT_EQ(result.kept_paused[0], 401u);
    std::vector<HostTaskRecord> records;
    ASSERT_TRUE(store.load(records, error));
    ASSERT_EQ(records.size(), 2u);
    EXPECT_TRUE(records[0].user_paused);
    EXPECT_EQ(records[0].checkpoint.status, TaskStatus::Paused);
    EXPECT_FALSE(records[1].user_paused);
    EXPECT_EQ(records[1].checkpoint.status, TaskStatus::Downloading);
}

TEST(ResourcePolicyTest, BudgetLimitsFromDecisionBoundFlowsAndPendingWrites) {
    ResourcePolicyConfig cfg;
    cfg.low_battery_flow_limit = 1;
    cfg.wifi_flow_limit = 3;
    cfg.low_battery_write_limit = 1024;
    cfg.pending_write_limit = 4096;
    ResourcePolicyController controller(cfg);
    const auto low = controller.evaluate(wifi(5, false));
    DataFlowBudget low_flows(low.max_flows, low.max_flows, low.max_flows);
    PendingWriteBudget low_writes(low.pending_write_limit, 512);
    auto flow1 = low_flows.acquire("t1", "h1", std::chrono::milliseconds(20));
    auto flow2 = low_flows.acquire("t2", "h2", std::chrono::milliseconds(20));
    EXPECT_TRUE(flow1.has_value());
    EXPECT_FALSE(flow2.has_value());
    auto write1 = low_writes.reserve(1024, std::chrono::milliseconds(20));
    auto write2 = low_writes.reserve(1, std::chrono::milliseconds(20));
    EXPECT_TRUE(write1.has_value());
    EXPECT_FALSE(write2.has_value());

    const auto normal = controller.evaluate(wifi());
    DataFlowBudget normal_flows(normal.max_flows, normal.max_flows,
                                normal.max_flows);
    PendingWriteBudget normal_writes(normal.pending_write_limit, 1024);
    EXPECT_TRUE(normal_flows.acquire("t1", "h1", std::chrono::milliseconds(20)).has_value());
    EXPECT_TRUE(normal_flows.acquire("t2", "h2", std::chrono::milliseconds(20)).has_value());
    EXPECT_TRUE(normal_flows.acquire("t3", "h3", std::chrono::milliseconds(20)).has_value());
    EXPECT_TRUE(normal_writes.reserve(4096, std::chrono::milliseconds(20)).has_value());
}

TEST(ResourcePolicyTest, ExplicitMeteredAndRoamingPermissionsAllowTransfer) {
    ResourcePolicyConfig cfg;
    cfg.allow_metered = true;
    cfg.allow_roaming = true;
    cfg.metered_rate = 2048;
    cfg.metered_flow_limit = 2;
    ResourcePolicyController controller(cfg);
    auto state = wifi();
    state.network.wifi = false;
    state.network.metered = true;
    state.network.roaming = true;
    const auto decision = controller.evaluate(state);
    EXPECT_TRUE(decision.allow_new_transfers);
    EXPECT_EQ(decision.reason_code, "metered_allowed");
    EXPECT_EQ(decision.rate_limit, 2048u);
    EXPECT_EQ(decision.max_flows, 2u);
}

TEST(ResourcePolicyTest, BandwidthBudgetTryConsumeReflectsPolicyRate) {
    ResourcePolicyConfig cfg;
    cfg.wifi_rate = 1000000;
    cfg.low_battery_rate = 6400;
    auto budget = std::make_shared<BandwidthBudget>(1024, 64);
    ResourcePolicyController controller(cfg, budget);
    EXPECT_TRUE(budget->try_consume(64));
    EXPECT_FALSE(budget->try_consume(64));
    controller.apply(wifi(10, false), {});
    EXPECT_EQ(budget->rate(), 6400u);
    EXPECT_FALSE(budget->try_consume(64));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    EXPECT_TRUE(budget->try_consume(64));
    controller.apply(wifi(), {});
    EXPECT_EQ(budget->rate(), 1000000u);
}

TEST(ResourcePolicyTest, WithoutLifecycleAllPausedCandidatesStayPaused) {
    ResourcePolicyController controller;
    const auto result = controller.apply(wifi(), {901, 902});
    EXPECT_TRUE(result.resumed.empty());
    EXPECT_EQ(result.kept_paused, (std::vector<TaskId>{901, 902}));
}

} // namespace
} // namespace falcon
