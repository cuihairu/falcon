/**
 * @file host_task_store.hpp
 * @brief MOB-005 daemon-independent optional persistence and recovery
 *
 * Reuses the ARCH-024 shared checkpoint contract and the ARCH-013/014 recovery
 * rules. Independent mobile/desktop hosts choose an in-memory store or the
 * optional SQLite store (Falcon::host_sqlite_store); recovery is explicit and
 * only runs once listeners, dependencies and in-flight persistence have
 * drained, so terminal states are never restarted and paused user intent wins
 * over a stale active checkpoint.
 */
#pragma once

#include <falcon/task_checkpoint.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace falcon {

constexpr int kHostTaskSchemaVersion = 2;

struct HostTaskRecord {
    TaskCheckpointFields checkpoint;
    TaskGeneration generation = 0;
    std::uint64_t revision = 0;
    /// Start intent from a previous session; false means never auto-start.
    bool run_requested = false;
    /// Explicit user pause intent; wins over an active checkpoint on recovery.
    bool user_paused = false;
    int schema_version = kHostTaskSchemaVersion;
};

enum class HostRecoveryAction : std::uint8_t {
    Skip,
    Start,
    ResumePaused,
    RestoreTerminal,
    MigratedTerminal,
};

struct RecoveryDecision {
    TaskId task_id = INVALID_TASK_ID;
    HostRecoveryAction action = HostRecoveryAction::Skip;
    std::string reason_code;
};

class IHostTaskStore {
public:
    virtual ~IHostTaskStore() = default;  // GCOVR_EXCL_LINE
    [[nodiscard]] virtual const char* backend_name() const noexcept = 0;
    virtual bool load(std::vector<HostTaskRecord>& out,
                      std::string& error) = 0;
    virtual bool save(const HostTaskRecord& record, std::string& error) = 0;
    virtual bool erase(TaskId task_id, std::string& error) = 0;
    virtual bool flush_durable(std::string& error) = 0;
};

class MemoryHostTaskStore final : public IHostTaskStore {
public:
    [[nodiscard]] const char* backend_name() const noexcept override {
        return "memory";
    }
    bool load(std::vector<HostTaskRecord>& out, std::string& error) override;
    bool save(const HostTaskRecord& record, std::string& error) override;
    bool erase(TaskId task_id, std::string& error) override;
    bool flush_durable(std::string& error) override;
    [[nodiscard]] std::size_t size() const noexcept { return records_.size(); }

private:
    std::map<TaskId, HostTaskRecord> records_;
};

/// Monotonic checkpoint comparison shared by all store backends (ARCH-024).
[[nodiscard]] bool host_task_is_newer(const HostTaskRecord& candidate,
                                      const HostTaskRecord& existing) noexcept;

/// Migrates v1 records and computes the recovery action for one record.
[[nodiscard]] RecoveryDecision classify_host_recovery(
    const HostTaskRecord& record, bool listener_ready,
    bool dependencies_ready);

/// Richer recovery step including ARCH-014 drain waiting.
struct HostRecoveryOutcome {
    bool ready = false;
    bool quiesced = false;
    std::size_t unfinished_operations = 0;
    std::vector<RecoveryDecision> decisions;
    std::string error;
};

class HostTaskRecovery {
public:
    /// Wait for in-flight execution/events/persistence to drain, then load,
    /// classify and persist migrated/degraded records.
    static HostRecoveryOutcome recover(
        IHostTaskStore& store, bool listener_ready, bool dependencies_ready,
        const std::function<std::size_t()>& pending_operations = {},
        std::uint64_t drain_timeout_ms = 0);
};

const char* host_recovery_action_name(HostRecoveryAction action) noexcept;

} // namespace falcon
