/**
 * @file execution_backend.hpp
 * @brief MOB-002 execution backend abstraction for native / system / remote transfer
 *
 * Preserves native TransferSession execution while also modeling a system
 * transfer agent (either OS-scheduled app execution or OS-owned transfer) and a
 * remote Daemon backend. Every backend declares its capabilities up front and
 * the router rejects unsupported operations before touching backend state.
 * start_immediately=false is an explicit DeferredStart capability so remote
 * backends can never silently ignore the user's "do not start" intent
 * (ARCH-019).
 */
#pragma once

#include <falcon/transfer_session.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace falcon {

enum class ExecutionBackendKind : std::uint8_t {
    NativeEngine,
    SystemTransferAgent,
    RemoteDaemon,
};

enum class SystemAgentMode : std::uint8_t {
    None,
    /// OS schedules the application; the transfer still runs in-process.
    AppScheduled,
    /// OS takes ownership of the transfer (DownloadManager / URLSession / request.agent).
    SystemOwned,
};

enum class ExecutionCapability : std::uint8_t {
    Create,
    Query,
    Pause,
    Resume,
    Cancel,
    /// Honour start_immediately=false on create without starting the transfer.
    DeferredStart,
};

enum class ExecutionStatus : std::uint8_t {
    Created,
    Running,
    Paused,
    Completed,
    Cancelled,
    Failed,
};

const char* execution_backend_kind_name(ExecutionBackendKind kind) noexcept;
const char* system_agent_mode_name(SystemAgentMode mode) noexcept;
const char* execution_capability_name(ExecutionCapability capability) noexcept;
const char* execution_status_name(ExecutionStatus status) noexcept;

struct ExecutionBackendDescriptor {
    ExecutionBackendKind kind = ExecutionBackendKind::NativeEngine;
    SystemAgentMode agent_mode = SystemAgentMode::None;
    std::vector<ExecutionCapability> capabilities;
};

struct ExecutionBackendRequest {
    std::string task_id;
    std::string backend_session_id;
    std::string url;
    std::string output_path;
    std::uint64_t generation = 0;
    bool start_immediately = true;
};

struct ExecutionBackendSnapshot {
    std::string backend_session_id;
    ExecutionBackendKind kind = ExecutionBackendKind::NativeEngine;
    SystemAgentMode agent_mode = SystemAgentMode::None;
    ExecutionStatus status = ExecutionStatus::Created;
    std::uint64_t bytes_downloaded = 0;
    std::uint64_t total_bytes = 0;
    std::uint64_t generation = 0;
    std::string reason_code;
};

struct ExecutionCapabilityDecision {
    bool allowed = false;
    std::string reason_code;
    std::string message;
};

struct ExecutionBackendResult {
    bool ok = false;
    ExecutionBackendSnapshot snapshot;
    std::string reason_code;
    std::string message;
};

class IExecutionBackend {
public:
    virtual ~IExecutionBackend() = default;  // GCOVR_EXCL_LINE
    [[nodiscard]] virtual const ExecutionBackendDescriptor& descriptor() const noexcept = 0;
    [[nodiscard]] virtual ExecutionCapabilityDecision capability(
        ExecutionCapability capability) const = 0;
    virtual ExecutionBackendResult create(const ExecutionBackendRequest& request) = 0;
    virtual ExecutionBackendResult query(const std::string& session_id) = 0;
    virtual ExecutionBackendResult pause(const std::string& session_id) = 0;
    virtual ExecutionBackendResult resume(const std::string& session_id) = 0;
    virtual ExecutionBackendResult cancel(const std::string& session_id) = 0;
};

/// Capability-gated router shared by native, system-agent and remote-daemon hosts.
class ExecutionBackendRouter {
public:
    bool register_backend(std::shared_ptr<IExecutionBackend> backend);
    [[nodiscard]] std::shared_ptr<IExecutionBackend> find_backend(
        ExecutionBackendKind kind, SystemAgentMode mode = SystemAgentMode::None) const;
    [[nodiscard]] ExecutionCapabilityDecision capability(
        ExecutionBackendKind kind, ExecutionCapability capability,
        SystemAgentMode mode = SystemAgentMode::None) const;

    ExecutionBackendResult create(ExecutionBackendKind kind,
                                  const ExecutionBackendRequest& request,
                                  SystemAgentMode mode = SystemAgentMode::None);
    ExecutionBackendResult query(ExecutionBackendKind kind,
                                 const std::string& session_id,
                                 SystemAgentMode mode = SystemAgentMode::None);
    ExecutionBackendResult pause(ExecutionBackendKind kind,
                                 const std::string& session_id,
                                 SystemAgentMode mode = SystemAgentMode::None);
    ExecutionBackendResult resume(ExecutionBackendKind kind,
                                  const std::string& session_id,
                                  SystemAgentMode mode = SystemAgentMode::None);
    ExecutionBackendResult cancel(ExecutionBackendKind kind,
                                  const std::string& session_id,
                                  SystemAgentMode mode = SystemAgentMode::None);

private:
    struct Entry {
        std::shared_ptr<IExecutionBackend> backend;
    };
    std::vector<Entry> backends_;
};

/// Native execution backend: delegates task-level control to injected hooks and
/// keeps the existing TransferSession factory as the actual transfer primitive.
class NativeExecutionBackend final : public IExecutionBackend {
public:
    struct ControlHooks {
        std::function<ExecutionBackendResult(const ExecutionBackendRequest&)> create;
        std::function<ExecutionBackendResult(const std::string&)> query;
        std::function<ExecutionBackendResult(const std::string&)> pause;
        std::function<ExecutionBackendResult(const std::string&)> resume;
        std::function<ExecutionBackendResult(const std::string&)> cancel;
    };

    explicit NativeExecutionBackend(ControlHooks hooks);

    void set_session_factory(
        std::function<std::unique_ptr<TransferSession>(const TransferSessionParameters&)> factory);
    [[nodiscard]] std::unique_ptr<TransferSession> create_native_session(
        const TransferSessionParameters& parameters) const;

    [[nodiscard]] const ExecutionBackendDescriptor& descriptor() const noexcept override;
    [[nodiscard]] ExecutionCapabilityDecision capability(
        ExecutionCapability capability) const override;
    ExecutionBackendResult create(const ExecutionBackendRequest& request) override;
    ExecutionBackendResult query(const std::string& session_id) override;
    ExecutionBackendResult pause(const std::string& session_id) override;
    ExecutionBackendResult resume(const std::string& session_id) override;
    ExecutionBackendResult cancel(const std::string& session_id) override;

private:
    ExecutionBackendDescriptor descriptor_;
    ControlHooks hooks_;
    std::function<std::unique_ptr<TransferSession>(const TransferSessionParameters&)>
        session_factory_;
};

} // namespace falcon
