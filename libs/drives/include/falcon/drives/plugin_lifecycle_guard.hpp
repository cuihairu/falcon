/**
 * @file plugin_lifecycle_guard.hpp
 * @brief PLUGCAT-005 plugin update/disable/uninstall/rollback lifecycle guard
 *
 * Protects active plugin versions with dependency-aware policies (Deny / Wait /
 * Cancel / RequireRestart), retains the last verified version for rollback,
 * refuses unsafe rollback when data migration failed, and never deletes user
 * downloads or other plugins' data on uninstall. An append-only checksummed
 * journal recovers interrupted staging on restart.
 */
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace falcon::drives {

enum class PluginLifecycleStatus : std::uint8_t {
    Active,
    Disabled,
    StagedUpdate,
    Uninstalled,
};

enum class PluginLifecycleAction : std::uint8_t {
    Update,
    Disable,
    Enable,
    Uninstall,
    Rollback,
};

enum class DependencyPolicy : std::uint8_t {
    Deny,
    Wait,
    Cancel,
    RequireRestart,
};

struct PluginVersion {
    std::string plugin_id;
    std::string version;
    std::string sha256;
    std::string package_path;
    std::string data_path;
};

struct PluginDependencies {
    std::size_t active_instances = 0;
    std::size_t active_tasks = 0;
    bool migration_failed = false;
    bool data_present = false;
};

struct LifecycleDecision {
    bool allowed = false;
    std::string reason_code;
    bool requires_restart = false;
    bool dependencies_cancelled = false;
    std::string active_version;
    std::string previous_version;
    std::string staged_version;
};

struct PluginLifecycleEvent {
    std::uint64_t sequence = 0;
    std::string plugin_id;
    PluginLifecycleAction action = PluginLifecycleAction::Update;
    std::string from_version;
    std::string to_version;
    std::string reason;
};

struct PluginSlot {
    std::string plugin_id;
    PluginVersion active;
    PluginVersion previous;
    PluginVersion staged;
    PluginLifecycleStatus status = PluginLifecycleStatus::Active;
    bool staging_in_progress = false;
};

class PluginLifecycleGuard {
public:
    explicit PluginLifecycleGuard(std::filesystem::path state_dir = {});

    /// Register an initially verified plugin version.
    bool register_plugin(const PluginVersion& version, std::string& error);

    LifecycleDecision update(
        const PluginVersion& candidate,
        const PluginDependencies& deps,
        DependencyPolicy policy,
        const std::function<bool()>& cancel_dependencies = {});
    LifecycleDecision disable(
        const std::string& plugin_id,
        const PluginDependencies& deps,
        DependencyPolicy policy,
        const std::function<bool()>& cancel_dependencies = {});
    LifecycleDecision enable(const std::string& plugin_id);
    LifecycleDecision uninstall(
        const std::string& plugin_id,
        const PluginDependencies& deps,
        DependencyPolicy policy,
        const std::function<bool()>& cancel_dependencies = {});
    LifecycleDecision rollback(
        const std::string& plugin_id,
        const PluginDependencies& deps,
        DependencyPolicy policy,
        const std::function<bool()>& cancel_dependencies = {});

    /// Called after restart with the actual load outcome of a staged version.
    bool confirm_restart_load(const std::string& plugin_id, bool load_ok,
                              std::string& error);

    /// Discard an interrupted staging record and keep the active verified one.
    bool recover_interrupted_staging(std::string& error);

    [[nodiscard]] bool get_slot(const std::string& plugin_id,
                                PluginSlot& out) const;
    [[nodiscard]] std::vector<PluginLifecycleEvent> events(
        const std::string& plugin_id = {}) const;
    [[nodiscard]] std::size_t staging_in_progress_count() const;

private:
    LifecycleDecision check_dependencies(
        PluginLifecycleAction action, const PluginDependencies& deps,
        DependencyPolicy policy,
        const std::function<bool()>& cancel_dependencies) const;
    bool append_journal(const std::string& kind, const PluginVersion& version,
                        PluginLifecycleStatus status, std::string& error);
    void load();
    void apply_entry(const std::string& kind, const PluginVersion& version,
                     PluginLifecycleStatus status);
    void record_event(PluginLifecycleAction action, const std::string& plugin_id,
                      const std::string& from_version,
                      const std::string& to_version,
                      const std::string& reason);

    std::filesystem::path journal_path_;
    std::map<std::string, PluginSlot> slots_;
    std::vector<PluginLifecycleEvent> events_;
    std::uint64_t journal_sequence_ = 0;
    std::size_t torn_tail_bytes_ = 0;
};

const char* plugin_lifecycle_status_name(PluginLifecycleStatus status) noexcept;
const char* plugin_lifecycle_action_name(PluginLifecycleAction action) noexcept;

} // namespace falcon::drives
