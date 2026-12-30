/**
 * @file execution_backend_test.cpp
 * @brief MOB-002 execution backend abstraction tests with mock backends
 */

#include <falcon/execution_backend.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace falcon {
namespace {

struct MockSession {
    ExecutionBackendSnapshot snapshot;
    bool os_owned = false;
};

class MockExecutionBackend final : public IExecutionBackend {
public:
    explicit MockExecutionBackend(ExecutionBackendDescriptor descriptor)
        : descriptor_(std::move(descriptor)) {}

    void deny(ExecutionCapability capability, std::string reason) {
        denials_[capability] = std::move(reason);
    }

    void restore(ExecutionCapability capability) {
        denials_.erase(capability);
    }

    [[nodiscard]] const ExecutionBackendDescriptor& descriptor()
        const noexcept override {
        return descriptor_;
    }

    [[nodiscard]] ExecutionCapabilityDecision capability(
        ExecutionCapability capability) const override {
        const auto denial = denials_.find(capability);
        if (denial != denials_.end()) {
            return {false, "unsupported_capability", denial->second};
        }
        const bool allowed =
            std::find(descriptor_.capabilities.begin(),
                      descriptor_.capabilities.end(),
                      capability) != descriptor_.capabilities.end();
        return {allowed, allowed ? "" : "unsupported_capability",
                allowed ? "" : std::string("capability not declared")};
    }

    ExecutionBackendResult create(const ExecutionBackendRequest& request) override {
        ++create_calls;
        if (sessions_.count(request.backend_session_id)) {
            return fail("session_exists", "session already exists");
        }
        MockSession session;
        session.snapshot.backend_session_id = request.backend_session_id;
        session.snapshot.kind = descriptor_.kind;
        session.snapshot.agent_mode = descriptor_.agent_mode;
        session.snapshot.generation = request.generation;
        session.snapshot.status = request.start_immediately
                                      ? ExecutionStatus::Running
                                      : ExecutionStatus::Created;
        session.snapshot.total_bytes = 4096;
        if (request.start_immediately) {
            if (descriptor_.agent_mode == SystemAgentMode::AppScheduled) {
                ++scheduled_wakeups;
            } else if (descriptor_.agent_mode == SystemAgentMode::SystemOwned) {
                ++os_handoffs;
                session.os_owned = true;
            } else if (descriptor_.kind == ExecutionBackendKind::RemoteDaemon) {
                ++remote_rpc_calls;
            }
        }
        sessions_[request.backend_session_id] = session;
        return ok(session.snapshot);
    }

    ExecutionBackendResult query(const std::string& session_id) override {
        ++query_calls;
        const auto it = sessions_.find(session_id);
        if (it == sessions_.end()) return fail("session_not_found", "unknown session");
        return ok(it->second.snapshot);
    }

    ExecutionBackendResult pause(const std::string& session_id) override {
        ++pause_calls;
        const auto it = sessions_.find(session_id);
        if (it == sessions_.end()) return fail("session_not_found", "unknown session");
        if (it->second.snapshot.status == ExecutionStatus::Running) {
            it->second.snapshot.status = ExecutionStatus::Paused;
        }
        return ok(it->second.snapshot);
    }

    ExecutionBackendResult resume(const std::string& session_id) override {
        ++resume_calls;
        const auto it = sessions_.find(session_id);
        if (it == sessions_.end()) return fail("session_not_found", "unknown session");
        if (it->second.snapshot.status == ExecutionStatus::Paused ||
            it->second.snapshot.status == ExecutionStatus::Created) {
            it->second.snapshot.status = ExecutionStatus::Running;
            if (descriptor_.agent_mode == SystemAgentMode::AppScheduled) {
                ++scheduled_wakeups;
            } else if (descriptor_.agent_mode == SystemAgentMode::SystemOwned) {
                ++os_handoffs;
                it->second.os_owned = true;
            } else if (descriptor_.kind == ExecutionBackendKind::RemoteDaemon) {
                ++remote_rpc_calls;
            }
        }
        return ok(it->second.snapshot);
    }

    ExecutionBackendResult cancel(const std::string& session_id) override {
        ++cancel_calls;
        const auto it = sessions_.find(session_id);
        if (it == sessions_.end()) return fail("session_not_found", "unknown session");
        it->second.snapshot.status = ExecutionStatus::Cancelled;
        return ok(it->second.snapshot);
    }

    void advance(const std::string& session_id, std::uint64_t bytes) {
        auto& snapshot = sessions_.at(session_id).snapshot;
        snapshot.bytes_downloaded += bytes;
    }

    int create_calls = 0;
    int query_calls = 0;
    int pause_calls = 0;
    int resume_calls = 0;
    int cancel_calls = 0;
    int scheduled_wakeups = 0;
    int os_handoffs = 0;
    int remote_rpc_calls = 0;

private:
    static ExecutionBackendResult ok(const ExecutionBackendSnapshot& snapshot) {
        ExecutionBackendResult result;
        result.ok = true;
        result.snapshot = snapshot;
        return result;
    }
    static ExecutionBackendResult fail(std::string code, std::string message) {
        ExecutionBackendResult result;
        result.ok = false;
        result.reason_code = std::move(code);
        result.message = std::move(message);
        return result;
    }

    ExecutionBackendDescriptor descriptor_;
    std::map<std::string, MockSession> sessions_;
    std::map<ExecutionCapability, std::string> denials_;
};

ExecutionBackendDescriptor full_descriptor(
    ExecutionBackendKind kind, SystemAgentMode mode = SystemAgentMode::None) {
    return {kind, mode,
            {ExecutionCapability::Create,  ExecutionCapability::Query,
             ExecutionCapability::Pause,   ExecutionCapability::Resume,
             ExecutionCapability::Cancel,  ExecutionCapability::DeferredStart}};
}

ExecutionBackendRequest make_request(bool start_immediately = false) {
    return {"task-1", "session-1", "https://example.invalid/file.bin",
            "C:/downloads/file.bin", 7, start_immediately};
}

class StubTransferSession final : public TransferSession {
public:
    explicit StubTransferSession(TransferSessionParameters params)
        : params_(std::move(params)) {}
    [[nodiscard]] const TransferSessionParameters& parameters()
        const noexcept override {
        return params_;
    }
    void run(TransferEventEmitter&, TransferWriteBarrier&,
             const std::function<bool()>&) override {}

private:
    TransferSessionParameters params_;
};

TEST(ExecutionBackendTest, AllBackendsHonourDeferredStartAndUniformControl) {
    struct Case {
        ExecutionBackendKind kind;
        SystemAgentMode mode;
    };
    const std::vector<Case> cases = {
        {ExecutionBackendKind::NativeEngine, SystemAgentMode::None},
        {ExecutionBackendKind::SystemTransferAgent, SystemAgentMode::AppScheduled},
        {ExecutionBackendKind::SystemTransferAgent, SystemAgentMode::SystemOwned},
        {ExecutionBackendKind::RemoteDaemon, SystemAgentMode::None},
    };
    for (const auto& test_case : cases) {
        ExecutionBackendRouter router;
        auto backend = std::make_shared<MockExecutionBackend>(
            full_descriptor(test_case.kind, test_case.mode));
        ASSERT_TRUE(router.register_backend(backend));

        const auto created = router.create(test_case.kind, make_request(false),
                                           test_case.mode);
        ASSERT_TRUE(created.ok) << execution_backend_kind_name(test_case.kind);
        EXPECT_EQ(created.snapshot.status, ExecutionStatus::Created);
        EXPECT_EQ(created.snapshot.generation, 7u);
        EXPECT_EQ(backend->scheduled_wakeups, 0);
        EXPECT_EQ(backend->os_handoffs, 0);
        EXPECT_EQ(backend->remote_rpc_calls, 0);

        const auto resumed = router.resume(test_case.kind, "session-1",
                                           test_case.mode);
        ASSERT_TRUE(resumed.ok);
        EXPECT_EQ(resumed.snapshot.status, ExecutionStatus::Running);

        backend->advance("session-1", 1024);
        const auto queried = router.query(test_case.kind, "session-1",
                                          test_case.mode);
        ASSERT_TRUE(queried.ok);
        EXPECT_EQ(queried.snapshot.bytes_downloaded, 1024u);
        EXPECT_EQ(queried.snapshot.total_bytes, 4096u);
        EXPECT_EQ(queried.snapshot.kind, test_case.kind);
        EXPECT_EQ(queried.snapshot.agent_mode, test_case.mode);

        const auto paused = router.pause(test_case.kind, "session-1",
                                         test_case.mode);
        ASSERT_TRUE(paused.ok);
        EXPECT_EQ(paused.snapshot.status, ExecutionStatus::Paused);

        const auto restarted = router.resume(test_case.kind, "session-1",
                                             test_case.mode);
        ASSERT_TRUE(restarted.ok);
        EXPECT_EQ(restarted.snapshot.status, ExecutionStatus::Running);

        const auto cancelled = router.cancel(test_case.kind, "session-1",
                                             test_case.mode);
        ASSERT_TRUE(cancelled.ok);
        EXPECT_EQ(cancelled.snapshot.status, ExecutionStatus::Cancelled);
        EXPECT_EQ(backend->create_calls, 1);
        EXPECT_EQ(backend->query_calls, 1);
        EXPECT_EQ(backend->pause_calls, 1);
        EXPECT_EQ(backend->resume_calls, 2);
        EXPECT_EQ(backend->cancel_calls, 1);
    }
}

TEST(ExecutionBackendTest, SystemAgentDistinguishesAppScheduledFromSystemOwned) {
    ExecutionBackendRouter router;
    auto app_backend = std::make_shared<MockExecutionBackend>(full_descriptor(
        ExecutionBackendKind::SystemTransferAgent, SystemAgentMode::AppScheduled));
    auto os_backend = std::make_shared<MockExecutionBackend>(full_descriptor(
        ExecutionBackendKind::SystemTransferAgent, SystemAgentMode::SystemOwned));
    ASSERT_TRUE(router.register_backend(app_backend));
    ASSERT_TRUE(router.register_backend(os_backend));

    auto app = router.create(ExecutionBackendKind::SystemTransferAgent,
                             make_request(true), SystemAgentMode::AppScheduled);
    auto os = router.create(ExecutionBackendKind::SystemTransferAgent,
                            make_request(true), SystemAgentMode::SystemOwned);
    ASSERT_TRUE(app.ok);
    ASSERT_TRUE(os.ok);
    EXPECT_EQ(app_backend->scheduled_wakeups, 1);
    EXPECT_EQ(app_backend->os_handoffs, 0);
    EXPECT_EQ(os_backend->os_handoffs, 1);
    EXPECT_EQ(os_backend->scheduled_wakeups, 0);
    EXPECT_EQ(app.snapshot.status, ExecutionStatus::Running);
    EXPECT_EQ(os.snapshot.status, ExecutionStatus::Running);
    EXPECT_STREQ(system_agent_mode_name(app.snapshot.agent_mode), "app_scheduled");
    EXPECT_STREQ(system_agent_mode_name(os.snapshot.agent_mode), "system_owned");
}

TEST(ExecutionBackendTest, UnsupportedCapabilityDeniesExplicitlyWithoutSideEffects) {
    ExecutionBackendRouter router;
    auto os_backend = std::make_shared<MockExecutionBackend>(full_descriptor(
        ExecutionBackendKind::SystemTransferAgent, SystemAgentMode::SystemOwned));
    ASSERT_TRUE(router.register_backend(os_backend));

    ASSERT_TRUE(router.create(ExecutionBackendKind::SystemTransferAgent,
                              make_request(false),
                              SystemAgentMode::SystemOwned).ok);
    ASSERT_TRUE(router.resume(ExecutionBackendKind::SystemTransferAgent,
                              "session-1",
                              SystemAgentMode::SystemOwned).ok);
    ASSERT_TRUE(router.pause(ExecutionBackendKind::SystemTransferAgent,
                             "session-1",
                             SystemAgentMode::SystemOwned).ok);
    os_backend->deny(ExecutionCapability::Resume,
                     "system_transfer_resume_requires_reissue");
    const int resume_calls_before = os_backend->resume_calls;

    const auto denied = router.resume(ExecutionBackendKind::SystemTransferAgent,
                                      "session-1",
                                      SystemAgentMode::SystemOwned);
    EXPECT_FALSE(denied.ok);
    EXPECT_EQ(denied.reason_code, "unsupported_capability");
    EXPECT_NE(denied.message.find("system_transfer_resume_requires_reissue"),
              std::string::npos);
    EXPECT_EQ(os_backend->resume_calls, resume_calls_before);
    EXPECT_EQ(router.query(ExecutionBackendKind::SystemTransferAgent,
                           "session-1", SystemAgentMode::SystemOwned)
                  .snapshot.status,
              ExecutionStatus::Paused);

    auto daemon = std::make_shared<MockExecutionBackend>(
        full_descriptor(ExecutionBackendKind::RemoteDaemon));
    daemon->deny(ExecutionCapability::DeferredStart,
                 "remote_daemon_ignores_start_immediately");
    ASSERT_TRUE(router.register_backend(daemon));
    const auto deferred = router.create(ExecutionBackendKind::RemoteDaemon,
                                        make_request(false));
    EXPECT_FALSE(deferred.ok);
    EXPECT_EQ(deferred.reason_code, "unsupported_capability");
    EXPECT_NE(deferred.message.find("remote_daemon_ignores_start_immediately"),
              std::string::npos);
    EXPECT_EQ(daemon->create_calls, 0);
    EXPECT_TRUE(router.create(ExecutionBackendKind::RemoteDaemon,
                              make_request(true)).ok);
    EXPECT_EQ(daemon->create_calls, 1);
    EXPECT_EQ(daemon->remote_rpc_calls, 1);
}

TEST(ExecutionBackendTest, InvalidRequestsAndUnknownSessionsNeverReachBackend) {
    ExecutionBackendRouter router;
    auto backend = std::make_shared<MockExecutionBackend>(
        full_descriptor(ExecutionBackendKind::NativeEngine));
    ASSERT_TRUE(router.register_backend(backend));

    auto bad = make_request(false);
    bad.url.clear();
    EXPECT_EQ(router.create(ExecutionBackendKind::NativeEngine, bad).reason_code,
              "invalid_request");
    bad = make_request(false);
    bad.output_path.clear();
    EXPECT_EQ(router.create(ExecutionBackendKind::NativeEngine, bad).reason_code,
              "invalid_request");
    EXPECT_EQ(router.create(ExecutionBackendKind::NativeEngine, {}).reason_code,
              "invalid_request");
    EXPECT_EQ(router.query(ExecutionBackendKind::NativeEngine, "").reason_code,
              "invalid_session");
    EXPECT_EQ(router.pause(ExecutionBackendKind::NativeEngine, "").reason_code,
              "invalid_session");
    EXPECT_EQ(backend->create_calls, 0);
    EXPECT_EQ(backend->query_calls, 0);
    EXPECT_EQ(backend->pause_calls, 0);

    ASSERT_TRUE(router.create(ExecutionBackendKind::NativeEngine,
                              make_request(true)).ok);
    EXPECT_EQ(router.query(ExecutionBackendKind::NativeEngine, "missing")
                  .reason_code,
              "session_not_found");
    EXPECT_EQ(backend->query_calls, 1);
}

TEST(ExecutionBackendTest, NativeBackendPreservesTransferSessionFactory) {
    NativeExecutionBackend::ControlHooks hooks;
    NativeExecutionBackend backend(std::move(hooks));
    EXPECT_EQ(backend.capability(ExecutionCapability::DeferredStart).allowed, true);
    EXPECT_EQ(backend.capability(ExecutionCapability::Cancel).allowed, true);
    EXPECT_EQ(backend.create(make_request(true)).reason_code, "hook_missing");

    TransferSessionParameters params;
    params.url = "https://example.invalid/file.bin";
    params.output_path = "C:/downloads/file.bin";
    EXPECT_EQ(backend.create_native_session(params), nullptr);

    backend.set_session_factory([](const TransferSessionParameters& p) {
        return std::make_unique<StubTransferSession>(p);
    });
    auto session = backend.create_native_session(params);
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(session->parameters().url, params.url);
    EXPECT_EQ(session->parameters().output_path, params.output_path);
}

TEST(ExecutionBackendTest, RouterRejectsInvalidDescriptorAndUnregisteredBackend) {
    ExecutionBackendRouter router;
    EXPECT_FALSE(router.register_backend(nullptr));
    auto broken = std::make_shared<MockExecutionBackend>(
        ExecutionBackendDescriptor{ExecutionBackendKind::SystemTransferAgent,
                                   SystemAgentMode::None, {}});
    EXPECT_FALSE(router.register_backend(broken));

    auto daemon = std::make_shared<MockExecutionBackend>(
        full_descriptor(ExecutionBackendKind::RemoteDaemon));
    EXPECT_TRUE(router.register_backend(daemon));
    EXPECT_FALSE(router.register_backend(daemon));
    EXPECT_EQ(router.capability(ExecutionBackendKind::NativeEngine,
                                ExecutionCapability::Create).reason_code,
              "backend_not_registered");
    EXPECT_EQ(router.create(ExecutionBackendKind::NativeEngine, make_request(true))
                  .reason_code,
              "backend_not_registered");
    EXPECT_EQ(router.cancel(ExecutionBackendKind::SystemTransferAgent,
                            "session-1", SystemAgentMode::SystemOwned)
                  .reason_code,
              "backend_not_registered");
    EXPECT_EQ(router.resume(ExecutionBackendKind::RemoteDaemon, "session-1")
                  .reason_code,
              "session_not_found");
}

TEST(ExecutionBackendTest, CoversAllEnumNamesAndRouterCapabilityRejections) {
    EXPECT_STREQ(execution_backend_kind_name(ExecutionBackendKind::NativeEngine),
                 "native_engine");
    EXPECT_STREQ(execution_backend_kind_name(ExecutionBackendKind::SystemTransferAgent),
                 "system_transfer_agent");
    EXPECT_STREQ(execution_backend_kind_name(ExecutionBackendKind::RemoteDaemon),
                 "remote_daemon");
    EXPECT_STREQ(execution_backend_kind_name(static_cast<ExecutionBackendKind>(255)),
                 "unknown");

    EXPECT_STREQ(system_agent_mode_name(SystemAgentMode::None), "none");
    EXPECT_STREQ(system_agent_mode_name(SystemAgentMode::AppScheduled), "app_scheduled");
    EXPECT_STREQ(system_agent_mode_name(SystemAgentMode::SystemOwned), "system_owned");
    EXPECT_STREQ(system_agent_mode_name(static_cast<SystemAgentMode>(255)), "unknown");

    EXPECT_STREQ(execution_capability_name(ExecutionCapability::Create), "create");
    EXPECT_STREQ(execution_capability_name(ExecutionCapability::Query), "query");
    EXPECT_STREQ(execution_capability_name(ExecutionCapability::Pause), "pause");
    EXPECT_STREQ(execution_capability_name(ExecutionCapability::Resume), "resume");
    EXPECT_STREQ(execution_capability_name(ExecutionCapability::Cancel), "cancel");
    EXPECT_STREQ(execution_capability_name(ExecutionCapability::DeferredStart),
                 "deferred_start");
    EXPECT_STREQ(execution_capability_name(static_cast<ExecutionCapability>(255)),
                 "unknown");

    EXPECT_STREQ(execution_status_name(ExecutionStatus::Created), "created");
    EXPECT_STREQ(execution_status_name(ExecutionStatus::Running), "running");
    EXPECT_STREQ(execution_status_name(ExecutionStatus::Paused), "paused");
    EXPECT_STREQ(execution_status_name(ExecutionStatus::Completed), "completed");
    EXPECT_STREQ(execution_status_name(ExecutionStatus::Cancelled), "cancelled");
    EXPECT_STREQ(execution_status_name(ExecutionStatus::Failed), "failed");
    EXPECT_STREQ(execution_status_name(static_cast<ExecutionStatus>(255)), "unknown");

    ExecutionBackendRouter router;
    auto backend = std::make_shared<MockExecutionBackend>(
        full_descriptor(ExecutionBackendKind::NativeEngine));
    ASSERT_TRUE(router.register_backend(backend));
    EXPECT_EQ(router.find_backend(ExecutionBackendKind::NativeEngine),
              backend);
    EXPECT_EQ(router.find_backend(ExecutionBackendKind::RemoteDaemon),
              nullptr);
    EXPECT_TRUE(router.capability(ExecutionBackendKind::NativeEngine,
                                  ExecutionCapability::Create).allowed);
    EXPECT_EQ(router.query(ExecutionBackendKind::RemoteDaemon, "s1").reason_code,
              "backend_not_registered");
    EXPECT_EQ(router.pause(ExecutionBackendKind::RemoteDaemon, "s1").reason_code,
              "backend_not_registered");
    EXPECT_EQ(router.resume(ExecutionBackendKind::RemoteDaemon, "s1").reason_code,
              "backend_not_registered");
    EXPECT_EQ(router.cancel(ExecutionBackendKind::RemoteDaemon, "s1").reason_code,
              "backend_not_registered");
    EXPECT_EQ(router.resume(ExecutionBackendKind::NativeEngine, "").reason_code,
              "invalid_session");
    EXPECT_EQ(router.pause(ExecutionBackendKind::NativeEngine, "").reason_code,
              "invalid_session");
    EXPECT_EQ(router.cancel(ExecutionBackendKind::NativeEngine, "").reason_code,
              "invalid_session");

    backend->deny(ExecutionCapability::Create, "create_denied");
    backend->deny(ExecutionCapability::Query, "query_denied");
    backend->deny(ExecutionCapability::Pause, "pause_denied");
    backend->deny(ExecutionCapability::Cancel, "cancel_denied");
    EXPECT_EQ(router.create(ExecutionBackendKind::NativeEngine, make_request(true))
                  .reason_code,
              "unsupported_capability");
    EXPECT_EQ(router.query(ExecutionBackendKind::NativeEngine, "s1").reason_code,
              "unsupported_capability");
    EXPECT_EQ(router.pause(ExecutionBackendKind::NativeEngine, "s1").reason_code,
              "unsupported_capability");
    EXPECT_EQ(router.cancel(ExecutionBackendKind::NativeEngine, "s1").reason_code,
              "unsupported_capability");

    NativeExecutionBackend::ControlHooks hooks;
    const auto ok_result = [](const std::string&) {
        ExecutionBackendResult result;
        result.ok = true;
        return result;
    };
    hooks.query = ok_result;
    hooks.pause = ok_result;
    hooks.resume = ok_result;
    hooks.cancel = [](const std::string&) {
        ExecutionBackendResult result;
        result.ok = true;
        return result;
    };
    hooks.create = [](const ExecutionBackendRequest&) {
        ExecutionBackendResult result;
        result.ok = true;
        return result;
    };
    NativeExecutionBackend native(std::move(hooks));
    const ExecutionBackendRequest request = make_request(true);
    EXPECT_TRUE(native.create(request).ok);
    EXPECT_TRUE(native.query("s1").ok);
    EXPECT_TRUE(native.pause("s1").ok);
    EXPECT_TRUE(native.resume("s1").ok);
    EXPECT_TRUE(native.cancel("s1").ok);
    EXPECT_EQ(native.capability(static_cast<ExecutionCapability>(255)).allowed, false);
    EXPECT_NE(native.capability(static_cast<ExecutionCapability>(255)).message.find("unknown"),
              std::string::npos);
}

TEST(ExecutionBackendTest, NativeDescriptorAndUnwiredHookErrors) {
    NativeExecutionBackend native({});
    EXPECT_EQ(native.descriptor().kind, ExecutionBackendKind::NativeEngine);
    EXPECT_FALSE(native.create({}).ok);
    EXPECT_FALSE(native.query("s1").ok);
    EXPECT_FALSE(native.pause("s1").ok);
    EXPECT_FALSE(native.resume("s1").ok);
    EXPECT_FALSE(native.cancel("s1").ok);
}

} // namespace
} // namespace falcon
