/**
 * @file execution_backend.cpp
 * @brief MOB-002 execution backend router and native TransferSession adapter
 */

#include <falcon/execution_backend.hpp>

#include <algorithm>
#include <utility>

namespace falcon {

const char* execution_backend_kind_name(ExecutionBackendKind kind) noexcept {
    switch (kind) {
        case ExecutionBackendKind::NativeEngine: return "native_engine";
        case ExecutionBackendKind::SystemTransferAgent: return "system_transfer_agent";
        case ExecutionBackendKind::RemoteDaemon: return "remote_daemon";
    }
    return "unknown";
}

const char* system_agent_mode_name(SystemAgentMode mode) noexcept {
    switch (mode) {
        case SystemAgentMode::None: return "none";
        case SystemAgentMode::AppScheduled: return "app_scheduled";
        case SystemAgentMode::SystemOwned: return "system_owned";
    }
    return "unknown";
}

const char* execution_capability_name(ExecutionCapability capability) noexcept {
    switch (capability) {
        case ExecutionCapability::Create: return "create";
        case ExecutionCapability::Query: return "query";
        case ExecutionCapability::Pause: return "pause";
        case ExecutionCapability::Resume: return "resume";
        case ExecutionCapability::Cancel: return "cancel";
        case ExecutionCapability::DeferredStart: return "deferred_start";
    }
    return "unknown";
}

const char* execution_status_name(ExecutionStatus status) noexcept {
    switch (status) {
        case ExecutionStatus::Created: return "created";
        case ExecutionStatus::Running: return "running";
        case ExecutionStatus::Paused: return "paused";
        case ExecutionStatus::Completed: return "completed";
        case ExecutionStatus::Cancelled: return "cancelled";
        case ExecutionStatus::Failed: return "failed";
    }
    return "unknown";
}

namespace {

bool has_capability(const ExecutionBackendDescriptor& descriptor,
                    ExecutionCapability capability) {
    return std::find(descriptor.capabilities.begin(),
                     descriptor.capabilities.end(),
                     capability) != descriptor.capabilities.end();
}

ExecutionBackendResult unsupported(const std::string& reason_code,
                                   const std::string& message) {
    ExecutionBackendResult result;
    result.ok = false;
    result.reason_code = reason_code;
    result.message = message;
    return result;
}  // GCOVR_EXCL_LINE

bool valid_descriptor(const ExecutionBackendDescriptor& descriptor) {
    if (descriptor.kind == ExecutionBackendKind::SystemTransferAgent) {
        return descriptor.agent_mode == SystemAgentMode::AppScheduled ||
               descriptor.agent_mode == SystemAgentMode::SystemOwned;
    }
    return descriptor.agent_mode == SystemAgentMode::None;
}

bool valid_request(const ExecutionBackendRequest& request) {
    return !request.task_id.empty() && !request.backend_session_id.empty() &&
           !request.url.empty() && !request.output_path.empty();
}

} // namespace

bool ExecutionBackendRouter::register_backend(
    std::shared_ptr<IExecutionBackend> backend) {
    if (!backend) return false;
    const auto& descriptor = backend->descriptor();
    if (!valid_descriptor(descriptor)) return false;
    if (find_backend(descriptor.kind, descriptor.agent_mode)) return false;
    backends_.push_back(Entry{std::move(backend)});
    return true;
}

std::shared_ptr<IExecutionBackend> ExecutionBackendRouter::find_backend(
    ExecutionBackendKind kind, SystemAgentMode mode) const {
    for (const auto& entry : backends_) {
        if (entry.backend->descriptor().kind == kind &&
            entry.backend->descriptor().agent_mode == mode) {
            return entry.backend;
        }
    }
    return {};
}

ExecutionCapabilityDecision ExecutionBackendRouter::capability(
    ExecutionBackendKind kind, ExecutionCapability capability,
    SystemAgentMode mode) const {
    const auto backend = find_backend(kind, mode);
    if (!backend) {
        return {false, "backend_not_registered",
                std::string("no backend registered for ") +
                    execution_backend_kind_name(kind) + "/" +
                    system_agent_mode_name(mode)};
    }
    return backend->capability(capability);
}

ExecutionBackendResult ExecutionBackendRouter::create(
    ExecutionBackendKind kind, const ExecutionBackendRequest& request,
    SystemAgentMode mode) {
    const auto backend = find_backend(kind, mode);
    if (!backend) {
        return unsupported("backend_not_registered",
                           std::string("no backend registered for ") +
                               execution_backend_kind_name(kind) + "/" +
                               system_agent_mode_name(mode));
    }
    if (!valid_request(request)) {
        return unsupported("invalid_request",
                           "task_id, backend_session_id, url and output_path are required");
    }
    const auto capability = backend->capability(ExecutionCapability::Create);
    if (!capability.allowed) {
        return unsupported("unsupported_capability",
                           std::string("create unsupported: ") + capability.message);
    }
    if (!request.start_immediately) {
        const auto deferred = backend->capability(ExecutionCapability::DeferredStart);
        if (!deferred.allowed) {
            return unsupported("unsupported_capability",
                               std::string("deferred start unsupported: ") +
                                   deferred.message);
        }
    }
    return backend->create(request);
}

ExecutionBackendResult ExecutionBackendRouter::query(
    ExecutionBackendKind kind, const std::string& session_id,
    SystemAgentMode mode) {
    const auto backend = find_backend(kind, mode);
    if (!backend) {
        return unsupported("backend_not_registered", "backend not registered");
    }
    if (session_id.empty()) {
        return unsupported("invalid_session", "session_id is required");
    }
    const auto capability = backend->capability(ExecutionCapability::Query);
    if (!capability.allowed) {
        return unsupported("unsupported_capability",
                           std::string("query unsupported: ") + capability.message);
    }
    return backend->query(session_id);
}

ExecutionBackendResult ExecutionBackendRouter::pause(
    ExecutionBackendKind kind, const std::string& session_id,
    SystemAgentMode mode) {
    const auto backend = find_backend(kind, mode);
    if (!backend) {
        return unsupported("backend_not_registered", "backend not registered");
    }
    if (session_id.empty()) {
        return unsupported("invalid_session", "session_id is required");
    }
    const auto capability = backend->capability(ExecutionCapability::Pause);
    if (!capability.allowed) {
        return unsupported("unsupported_capability",
                           std::string("pause unsupported: ") + capability.message);
    }
    return backend->pause(session_id);
}

ExecutionBackendResult ExecutionBackendRouter::resume(
    ExecutionBackendKind kind, const std::string& session_id,
    SystemAgentMode mode) {
    const auto backend = find_backend(kind, mode);
    if (!backend) {
        return unsupported("backend_not_registered", "backend not registered");
    }
    if (session_id.empty()) {
        return unsupported("invalid_session", "session_id is required");
    }
    const auto capability = backend->capability(ExecutionCapability::Resume);
    if (!capability.allowed) {
        return unsupported("unsupported_capability",
                           std::string("resume unsupported: ") + capability.message);
    }
    return backend->resume(session_id);
}

ExecutionBackendResult ExecutionBackendRouter::cancel(
    ExecutionBackendKind kind, const std::string& session_id,
    SystemAgentMode mode) {
    const auto backend = find_backend(kind, mode);
    if (!backend) {
        return unsupported("backend_not_registered", "backend not registered");
    }
    if (session_id.empty()) {
        return unsupported("invalid_session", "session_id is required");
    }
    const auto capability = backend->capability(ExecutionCapability::Cancel);
    if (!capability.allowed) {
        return unsupported("unsupported_capability",
                           std::string("cancel unsupported: ") + capability.message);
    }
    return backend->cancel(session_id);
}

NativeExecutionBackend::NativeExecutionBackend(ControlHooks hooks)
    : hooks_(std::move(hooks)) {
    descriptor_.kind = ExecutionBackendKind::NativeEngine;
    descriptor_.agent_mode = SystemAgentMode::None;
    descriptor_.capabilities = {
        ExecutionCapability::Create,  ExecutionCapability::Query,
        ExecutionCapability::Pause,   ExecutionCapability::Resume,
        ExecutionCapability::Cancel,  ExecutionCapability::DeferredStart,
    };
}

void NativeExecutionBackend::set_session_factory(
    std::function<std::unique_ptr<TransferSession>(const TransferSessionParameters&)>
        factory) {
    session_factory_ = std::move(factory);
}

std::unique_ptr<TransferSession> NativeExecutionBackend::create_native_session(
    const TransferSessionParameters& parameters) const {
    return session_factory_ ? session_factory_(parameters) : nullptr;
}

const ExecutionBackendDescriptor& NativeExecutionBackend::descriptor()
    const noexcept {
    return descriptor_;
}

ExecutionCapabilityDecision NativeExecutionBackend::capability(
    ExecutionCapability capability) const {
    const bool allowed = has_capability(descriptor_, capability);
    return {allowed, allowed ? "" : "unsupported_capability",
            allowed ? "" : std::string(execution_capability_name(capability)) +
                               " is not provided by the native engine"};
}

ExecutionBackendResult NativeExecutionBackend::create(
    const ExecutionBackendRequest& request) {
    if (!hooks_.create) {
        return unsupported("hook_missing", "native create hook is not wired");
    }
    return hooks_.create(request);
}

ExecutionBackendResult NativeExecutionBackend::query(
    const std::string& session_id) {
    if (!hooks_.query) {
        return unsupported("hook_missing", "native query hook is not wired");
    }
    return hooks_.query(session_id);
}

ExecutionBackendResult NativeExecutionBackend::pause(
    const std::string& session_id) {
    if (!hooks_.pause) {
        return unsupported("hook_missing", "native pause hook is not wired");
    }
    return hooks_.pause(session_id);
}

ExecutionBackendResult NativeExecutionBackend::resume(
    const std::string& session_id) {
    if (!hooks_.resume) {
        return unsupported("hook_missing", "native resume hook is not wired");
    }
    return hooks_.resume(session_id);
}

ExecutionBackendResult NativeExecutionBackend::cancel(
    const std::string& session_id) {
    if (!hooks_.cancel) {
        return unsupported("hook_missing", "native cancel hook is not wired");
    }
    return hooks_.cancel(session_id);
}

} // namespace falcon
