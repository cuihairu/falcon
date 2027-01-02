/**
 * @file resource_policy.cpp
 * @brief MOB-008 network/power budget arbitration
 */

#include <falcon/resource_policy.hpp>

#include <utility>

namespace falcon {

ResourcePolicyController::ResourcePolicyController(
    ResourcePolicyConfig config,
    std::shared_ptr<BandwidthBudget> rate_budget,
    AppLifecycleController* lifecycle)
    : config_(std::move(config)), rate_budget_(std::move(rate_budget)),
      lifecycle_(lifecycle) {}

ResourceDecision ResourcePolicyController::evaluate(
    const ResourceState& state) const {
    ResourceDecision decision;
    decision.allow_new_transfers = false;
    decision.allow_continue_active = false;

    if (!state.network.available) {
        decision.reason_code = "offline";
        decision.max_flows = 0;
        decision.pending_write_limit = 0;
        return decision;
    }
    if (state.network.roaming && !config_.allow_roaming) {
        decision.reason_code = "roaming_blocked";
        decision.max_flows = 0;
        decision.pending_write_limit = 0;
        return decision;
    }
    if (state.network.metered && !config_.allow_metered) {
        decision.reason_code = "metered_blocked";
        decision.max_flows = 0;
        decision.pending_write_limit = 0;
        return decision;
    }
    const bool low_battery = state.power.low_power_mode ||
                             (!state.power.charging &&
                              state.power.battery_percent <
                                  config_.low_battery_percent);
    if (low_battery) {
        decision.allow_new_transfers = false;
        decision.allow_continue_active = true;
        decision.reason_code = "low_battery";
        decision.rate_limit = config_.low_battery_rate;
        decision.max_flows = config_.low_battery_flow_limit;
        decision.pending_write_limit = config_.low_battery_write_limit;
        return decision;
    }
    decision.allow_new_transfers = true;
    decision.allow_continue_active = true;
    if (state.network.metered || !state.network.wifi) {
        decision.reason_code = state.network.metered ? "metered_allowed"
                                                     : "cellular_allowed";
        decision.rate_limit = config_.metered_rate;
        decision.max_flows = config_.metered_flow_limit;
    } else {
        decision.reason_code = "wifi_available";
        decision.rate_limit = config_.wifi_rate;
        decision.max_flows = config_.wifi_flow_limit;
    }
    decision.pending_write_limit = config_.pending_write_limit;
    return decision;
}  // GCOVR_EXCL_LINE

ResourceApplyResult ResourcePolicyController::apply(
    const ResourceState& state,
    const std::vector<TaskId>& paused_candidates) {
    ResourceApplyResult result;
    result.decision = evaluate(state);
    if (rate_budget_) {
        rate_budget_->set_rate(result.decision.rate_limit);
        result.rate_budget_updated = true;
    }
    for (const TaskId id : paused_candidates) {
        // MOB-007 user intent is authoritative; otherwise treat the candidate
        // as user-paused conservatively so budget restoration never auto-starts.
        const bool user_paused =
            lifecycle_ ? lifecycle_->is_user_paused(id) : true;
        if (user_paused) result.kept_paused.push_back(id);
        else result.resumed.push_back(id);
    }
    return result;
}  // GCOVR_EXCL_LINE

} // namespace falcon
