/**
 * @file resource_policy.hpp
 * @brief MOB-008 injected network/power/resource policy over shared budgets
 *
 * Maps injected network (Wi-Fi, metered, roaming, offline), battery and
 * charging state to the existing BandwidthBudget, DataFlowBudget and
 * PendingWriteBudget limits. Constraint restoration only relaxes budgets; it
 * NEVER auto-starts a task paused by the user (verified against MOB-007's user
 * intent and MOB-005's persisted record).
 */
#pragma once

#include <falcon/app_lifecycle_policy.hpp>
#include <falcon/bandwidth_budget.hpp>
#include <falcon/data_flow_budget.hpp>
#include <falcon/pending_write_budget.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace falcon {

struct NetworkState {
    bool available = true;
    bool wifi = true;
    bool metered = false;
    bool roaming = false;
};

struct PowerState {
    int battery_percent = 100;
    bool charging = true;
    bool low_power_mode = false;
};

struct ResourceState {
    NetworkState network;
    PowerState power;
    std::uint64_t now_ms = 0;
};

struct ResourcePolicyConfig {
    bool allow_metered = false;
    bool allow_roaming = false;
    int low_battery_percent = 20;
    BytesPerSecond wifi_rate = 0;           // 0 means unlimited
    BytesPerSecond metered_rate = 0;
    BytesPerSecond low_battery_rate = 0;
    std::size_t wifi_flow_limit = 8;
    std::size_t metered_flow_limit = 2;
    std::size_t low_battery_flow_limit = 1;
    std::size_t pending_write_limit = 4 * 1024 * 1024;
    std::size_t low_battery_write_limit = 1024 * 1024;
};

struct ResourceDecision {
    bool allow_new_transfers = false;
    bool allow_continue_active = false;
    std::string reason_code;
    BytesPerSecond rate_limit = 0;
    std::size_t max_flows = 0;
    std::size_t pending_write_limit = 0;
};

struct ResourceApplyResult {
    ResourceDecision decision;
    std::vector<TaskId> resumed;
    std::vector<TaskId> kept_paused;
    bool rate_budget_updated = false;
};

class ResourcePolicyController {
public:
    explicit ResourcePolicyController(
        ResourcePolicyConfig config = {},
        std::shared_ptr<BandwidthBudget> rate_budget = {},
        AppLifecycleController* lifecycle = {});

    [[nodiscard]] ResourceDecision evaluate(const ResourceState& state) const;

    /// Apply budgets and resource constraints; never resumes user-paused tasks.
    ResourceApplyResult apply(const ResourceState& state,
                              const std::vector<TaskId>& paused_candidates);

private:
    ResourcePolicyConfig config_;
    std::shared_ptr<BandwidthBudget> rate_budget_;
    AppLifecycleController* lifecycle_ = nullptr;
};

} // namespace falcon
