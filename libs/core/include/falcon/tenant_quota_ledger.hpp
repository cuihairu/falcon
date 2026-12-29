/**
 * @file tenant_quota_ledger.hpp
 * @brief SDK-021 device, traffic and concurrency quotas with tenant isolation
 *
 * Tracks device registrations, cumulative traffic within a bounded time window
 * and active concurrent tasks per exact (tenant, app, swarm) scope. Over-limit
 * requests fail closed with zero state mutation. An optional append-only
 * checksummed journal rebuilds counters, devices and active tasks after restart.
 */
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <falcon/tenant_scoped_index.hpp>

namespace falcon {

struct TenantQuotaPolicy {
    std::string tenant_id;
    std::size_t max_devices = 0;
    std::uint64_t max_bytes_per_window = 0;
    std::uint64_t window_seconds = 0;
    std::size_t max_concurrent_tasks = 0;
};

struct TenantQuotaRequest {
    TenantScope scope;
    std::string device_id;
    std::string task_id;
    std::uint64_t bytes = 0;
    std::uint64_t now_epoch = 0;
};

struct TenantQuotaUsage {
    std::size_t devices = 0;
    std::uint64_t traffic_bytes = 0;
    std::size_t concurrent_tasks = 0;
    std::uint64_t window_start_epoch = 0;
};

struct TenantQuotaDecision {
    bool allowed = false;
    std::string reason_code = "not_evaluated";
    std::string quota_key;
    TenantQuotaUsage usage;
};

struct TenantQuotaEvent {
    std::uint64_t sequence = 0;
    std::string quota_key;
    std::string action;
    std::string device_id;
    std::string task_id;
    std::uint64_t bytes = 0;
    std::string reason_code;
};

class TenantQuotaLedger {
public:
    explicit TenantQuotaLedger(std::filesystem::path state_dir = {});

    bool set_policy(const TenantQuotaPolicy& policy, std::string& error);
    [[nodiscard]] bool has_policy(const std::string& tenant_id) const;

    TenantQuotaDecision register_device(const TenantScope& scope,
                                        const std::string& device_id,
                                        std::uint64_t now_epoch);
    TenantQuotaDecision unregister_device(const TenantScope& scope,
                                          const std::string& device_id,
                                          std::uint64_t now_epoch);
    TenantQuotaDecision reserve(const TenantQuotaRequest& request);
    TenantQuotaDecision release(const TenantScope& scope,
                                const std::string& task_id,
                                std::uint64_t now_epoch);

    [[nodiscard]] TenantQuotaUsage snapshot(const TenantScope& scope,
                                            std::uint64_t now_epoch) const;
    [[nodiscard]] std::vector<TenantQuotaEvent> events(
        const std::string& quota_key = {}) const;
    [[nodiscard]] std::size_t torn_tail_bytes() const noexcept;

private:
    struct ScopeState {
        std::uint64_t window_start_epoch = 0;
        std::uint64_t traffic_bytes = 0;
        std::set<std::string> devices;
        std::set<std::string> active_tasks;
        std::map<std::string, std::string> task_device;
    };

    bool append_journal(const std::string& kind, const TenantScope& scope,
                        const std::string& device_id, const std::string& task_id,
                        std::uint64_t bytes, std::uint64_t now_epoch,
                        std::string& error);
    void load();
    void apply_entry(const std::string& kind, const TenantScope& scope,
                     const std::string& device_id, const std::string& task_id,
                     std::uint64_t bytes, std::uint64_t now_epoch);
    void record_event(const std::string& quota_key, const std::string& action,
                      const std::string& device_id, const std::string& task_id,
                      std::uint64_t bytes, const std::string& reason_code);
    static void roll_window(ScopeState& state,
                            const TenantQuotaPolicy& policy,
                            std::uint64_t now_epoch);
    static TenantQuotaUsage usage_of(const ScopeState& state,
                                     const TenantQuotaPolicy& policy,
                                     std::uint64_t now_epoch,
                                     bool* window_expired = nullptr);

    std::filesystem::path journal_path_;
    std::map<std::string, TenantQuotaPolicy> policies_;
    std::map<std::string, ScopeState> states_;
    std::vector<TenantQuotaEvent> events_;
    std::uint64_t journal_sequence_ = 0;
    std::size_t torn_tail_bytes_ = 0;
};

} // namespace falcon
