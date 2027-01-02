// Tests for DownloadEngine::refresh_task_url and TaskManager replacement queue.
// Covers validation order, sanitized probe options, generation guards and
// every RefreshStatus path without relying on a live network.

#include <falcon/download_engine.hpp>
#include <falcon/source_refresh.hpp>
#include "legacy_test_session.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

class RefreshTempDir {
public:
    RefreshTempDir() {
        static const std::uint64_t seed = [] {
            std::random_device rd;
            return static_cast<std::uint64_t>(rd()) << 32 |
                   static_cast<std::uint64_t>(rd());
        }();
        static std::uint64_t counter = 0;
        path_ = fs::temp_directory_path() /
                ("falcon-source-refresh-" + std::to_string(seed) + "-" +
                 std::to_string(counter++));
        fs::create_directories(path_);
    }
    ~RefreshTempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    RefreshTempDir(const RefreshTempDir&) = delete;
    RefreshTempDir& operator=(const RefreshTempDir&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

// Protocol handler with an injectable replacement validator and a fast
// deterministic transfer session.
class RefreshableHandler final : public falcon::IProtocolHandler,
                                 public falcon::ITransferSessionProvider,
                                 public falcon::ISourceRefreshProvider {
public:
    explicit RefreshableHandler(std::string proto = "refresh")
        : proto_(std::move(proto)) {}

    [[nodiscard]] std::string protocol_name() const override { return proto_; }
    [[nodiscard]] std::vector<std::string> supported_schemes() const override {
        return {proto_};
    }
    [[nodiscard]] bool can_handle(const std::string& url) const override {
        return url.rfind(proto_ + "://", 0) == 0;
    }
    [[nodiscard]] falcon::FileInfo get_file_info(
        const std::string& url, const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "file.bin";
        info.total_size = 100;
        info.supports_resume = true;
        return info;
    }
    std::unique_ptr<falcon::TransferSession> create_session(
        const falcon::TransferSessionParameters& parameters) override {
        {
            std::lock_guard<std::mutex> lock(session_mutex_);
            last_session_parameters = parameters;
        }
        return falcon::test::make_legacy_test_session(*this, parameters);
    }
    falcon::TransferSessionParameters session_parameters() const {
        std::lock_guard<std::mutex> lock(session_mutex_);
        return last_session_parameters;
    }
    void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        if (!task) return;
        task->mark_started();
        task->update_progress(100, 100, 100);
        task->set_status(falcon::TaskStatus::Completed);
    }
    void pause(falcon::DownloadTask::Ptr) override {}
    void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
    void cancel(falcon::DownloadTask::Ptr task) override {
        if (task) task->set_status(falcon::TaskStatus::Cancelled);
    }

    falcon::RefreshPlan validate_replacement(
        const std::string& previous_url, const std::string& replacement_url,
        const std::string& output_path, const falcon::DownloadOptions& options,
        const std::string& confirmed_sha256,
        const std::string& previous_scope) override {
        ++validate_calls;
        last_previous_url = previous_url;
        last_replacement_url = replacement_url;
        last_output_path = output_path;
        last_options = options;
        last_confirmed_sha256 = confirmed_sha256;
        last_previous_scope = previous_scope;
        if (on_validate) {
            return on_validate(previous_url, replacement_url, output_path,
                               options, confirmed_sha256, previous_scope);
        }
        falcon::RefreshPlan plan;
        plan.status = falcon::RefreshStatus::Validated;
        plan.info.url = replacement_url;
        plan.info.filename = "file.bin";
        plan.info.total_size = 100;
        plan.info.supports_resume = true;
        plan.info.resume_scope = "new-scope";
        return plan;
    }

    std::function<falcon::RefreshPlan(
        const std::string&, const std::string&, const std::string&,
        const falcon::DownloadOptions&, const std::string&,
        const std::string&)>
        on_validate;
    int validate_calls = 0;
    std::string last_previous_url;
    std::string last_replacement_url;
    std::string last_output_path;
    std::string last_confirmed_sha256;
    std::string last_previous_scope;
    falcon::DownloadOptions last_options;

private:
    falcon::TransferSessionParameters last_session_parameters;
    mutable std::mutex session_mutex_;
    std::string proto_;
};

// Handler without ISourceRefreshProvider for the Unsupported guard.
class PlainHandler final : public falcon::IProtocolHandler,
                           public falcon::ITransferSessionProvider {
public:
    [[nodiscard]] std::string protocol_name() const override { return "plain"; }
    [[nodiscard]] std::vector<std::string> supported_schemes() const override {
        return {"plain"};
    }
    [[nodiscard]] bool can_handle(const std::string& url) const override {
        return url.rfind("plain://", 0) == 0;
    }
    [[nodiscard]] falcon::FileInfo get_file_info(
        const std::string& url, const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.total_size = 100;
        info.supports_resume = true;
        return info;
    }
    std::unique_ptr<falcon::TransferSession> create_session(
        const falcon::TransferSessionParameters& parameters) override {
        return falcon::test::make_legacy_test_session(*this, parameters);
    }
    void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        if (task) task->set_status(falcon::TaskStatus::Completed);
    }
    void pause(falcon::DownloadTask::Ptr) override {}
    void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
    void cancel(falcon::DownloadTask::Ptr task) override {
        if (task) task->set_status(falcon::TaskStatus::Cancelled);
    }
};

falcon::DownloadOptions sensitive_options(const fs::path& dir) {
    falcon::DownloadOptions options;
    options.output_directory = dir.string();
    options.output_filename = "file.bin";
    options.resume_enabled = true;
    options.create_directory = true;
    options.headers["Authorization"] = "Bearer old-secret";
    options.referer = "https://old.invalid/private";
    options.http_username = "old-user";
    options.http_password = "old-password";
    options.client_certificate = "old-client.pem";
    options.client_private_key = "old-client.key";
    options.cookie_file = "old-cookies.txt";
    options.cookie_jar = "old-cookie-jar.txt";
    options.user_agent = "OldClient/1.0";
    options.verify_ssl = false;
    return options;
}

class SourceRefreshTest : public ::testing::Test {
protected:
    void SetUp() override {
        auto owned = std::make_unique<RefreshableHandler>();
        handler_ = owned.get();
        engine_.register_handler(std::move(owned));
    }

    falcon::TaskId add_paused_task(falcon::DownloadOptions options,
                                   const std::string& url = "refresh://host.invalid/old?sig=1") {
        options.output_filename = "file-" + std::to_string(next_task_index_++) + ".bin";
        auto task = engine_.add_task(url, options);
        EXPECT_NE(task, nullptr);
        if (!task) return falcon::INVALID_TASK_ID;
        EXPECT_TRUE(engine_.pause_task(task->id()));
        return task->id();
    }

    RefreshTempDir dir_;
    falcon::DownloadEngine engine_;
    RefreshableHandler* handler_ = nullptr;
    int next_task_index_ = 0;
    const std::string replacement_ = "refresh://host.invalid/new?sig=2";
};

TEST_F(SourceRefreshTest, UnknownTaskReturnsNotFound) {
    EXPECT_EQ(engine_.refresh_task_url(999999, replacement_),
              falcon::RefreshStatus::NotFound);
    EXPECT_EQ(handler_->validate_calls, 0);
}

TEST_F(SourceRefreshTest, PendingTaskIsBusy) {
    auto options = sensitive_options(dir_.path());
    auto task = engine_.add_task("refresh://host.invalid/old?sig=1", options);
    ASSERT_NE(task, nullptr);
    EXPECT_EQ(engine_.refresh_task_url(task->id(), replacement_),
              falcon::RefreshStatus::Busy);
    EXPECT_EQ(handler_->validate_calls, 0);
}

TEST_F(SourceRefreshTest, HandlerWithoutRefreshProviderIsUnsupported) {
    engine_.register_handler(std::make_unique<PlainHandler>());
    auto options = sensitive_options(dir_.path());
    auto task = engine_.add_task("plain://host.invalid/old?sig=1", options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine_.pause_task(task->id()));

    EXPECT_EQ(engine_.refresh_task_url(task->id(), "plain://host.invalid/new?sig=2"),
              falcon::RefreshStatus::Unsupported);
    EXPECT_EQ(handler_->validate_calls, 0);
}

TEST_F(SourceRefreshTest, ResumeDisabledOrMultiSourceIsUnsupported) {
    auto no_resume = sensitive_options(dir_.path());
    no_resume.resume_enabled = false;
    const auto id1 = add_paused_task(no_resume);
    EXPECT_EQ(engine_.refresh_task_url(id1, replacement_),
              falcon::RefreshStatus::Unsupported);

    auto multi = sensitive_options(dir_.path());
    multi.pull_multi_source = true;
    const auto id2 = add_paused_task(multi);
    EXPECT_EQ(engine_.refresh_task_url(id2, replacement_),
              falcon::RefreshStatus::Unsupported);
    EXPECT_EQ(handler_->validate_calls, 0);
}

TEST_F(SourceRefreshTest, EmptyOrIdenticalUrlIsInvalidUrl) {
    const auto id = add_paused_task(sensitive_options(dir_.path()));
    EXPECT_EQ(engine_.refresh_task_url(id, ""), falcon::RefreshStatus::InvalidUrl);
    EXPECT_EQ(engine_.refresh_task_url(id, "refresh://host.invalid/old?sig=1"),
              falcon::RefreshStatus::InvalidUrl);
    EXPECT_EQ(handler_->validate_calls, 0);
}

TEST_F(SourceRefreshTest, CapabilityDenialBlocksReplacementBeforeProbe) {
    const auto id = add_paused_task(sensitive_options(dir_.path()));
    engine_.set_capability_policy(
        std::make_shared<falcon::CapabilityPolicy>(
            falcon::InstanceConfigCapabilities{},
            std::set<std::string>{}, true));
    EXPECT_EQ(engine_.refresh_task_url(id, replacement_),
              falcon::RefreshStatus::CapabilityDenied);
    EXPECT_EQ(handler_->validate_calls, 0);
}

TEST_F(SourceRefreshTest, ReplacementResolvedToAnotherHandlerIsUnsupported) {
    engine_.register_handler(std::make_unique<RefreshableHandler>("other"));
    const auto id = add_paused_task(sensitive_options(dir_.path()));
    EXPECT_EQ(engine_.refresh_task_url(id, "other://host.invalid/new?sig=2"),
              falcon::RefreshStatus::Unsupported);
    EXPECT_EQ(handler_->validate_calls, 0);
}

TEST_F(SourceRefreshTest, ProviderStatusIsPropagatedWithoutPublishingReplacement) {
    const std::vector<falcon::RefreshStatus> statuses = {
        falcon::RefreshStatus::NoCheckpoint,
        falcon::RefreshStatus::IdentityUnknown,
        falcon::RefreshStatus::ContentChanged,
        falcon::RefreshStatus::RangeUnavailable,
        falcon::RefreshStatus::ProbeFailed,
        falcon::RefreshStatus::CapabilityDenied,
    };
    for (const auto status : statuses) {
        const auto id = add_paused_task(sensitive_options(dir_.path()));
        handler_->on_validate = [status](const auto&, const auto&, const auto&,
                                         const auto&, const auto&, const auto&) {
            falcon::RefreshPlan plan;
            plan.status = status;
            return plan;
        };
        EXPECT_EQ(engine_.refresh_task_url(id, replacement_), status);
        auto current = engine_.get_task(id);
        ASSERT_NE(current, nullptr);
        EXPECT_EQ(current->url(), "refresh://host.invalid/old?sig=1");
        EXPECT_EQ(current->status(), falcon::TaskStatus::Paused);
    }
}

TEST_F(SourceRefreshTest, ThrowingValidationProbeMapsToProbeFailed) {
    const auto id = add_paused_task(sensitive_options(dir_.path()));
    handler_->on_validate = [](const auto&, const auto&, const auto&,
                               const auto&, const auto&,
                               const auto&) -> falcon::RefreshPlan {
        throw std::runtime_error("probe unavailable");
    };
    EXPECT_EQ(engine_.refresh_task_url(id, replacement_),
              falcon::RefreshStatus::ProbeFailed);
    const auto current = engine_.get_task(id);
    ASSERT_NE(current, nullptr);
    EXPECT_EQ(current->url(), "refresh://host.invalid/old?sig=1");
}

TEST_F(SourceRefreshTest, MissingSizeOrScopeIsIdentityUnknown) {
    for (int variant = 0; variant < 2; ++variant) {
        const auto id = add_paused_task(sensitive_options(dir_.path()));
        handler_->on_validate = [variant](const auto&, const auto&, const auto&,
                                          const auto&, const auto&, const auto&) {
            falcon::RefreshPlan plan;
            plan.status = falcon::RefreshStatus::Validated;
            plan.info.total_size = variant == 0 ? 0 : 100;
            plan.info.resume_scope = variant == 0 ? "scope" : "";
            return plan;
        };
        EXPECT_EQ(engine_.refresh_task_url(id, replacement_),
                  falcon::RefreshStatus::IdentityUnknown);
    }
}

TEST_F(SourceRefreshTest, SavedTotalMismatchIsContentChanged) {
    const auto id = add_paused_task(sensitive_options(dir_.path()));
    auto task = engine_.get_task(id);
    ASSERT_NE(task, nullptr);
    task->update_progress(40, 100, 0);
    handler_->on_validate = [](const auto&, const auto&, const auto&,
                               const auto&, const auto&, const auto&) {
        falcon::RefreshPlan plan;
        plan.status = falcon::RefreshStatus::Validated;
        plan.info.total_size = 200;
        plan.info.resume_scope = "new-scope";
        return plan;
    };
    EXPECT_EQ(engine_.refresh_task_url(id, replacement_),
              falcon::RefreshStatus::ContentChanged);
    EXPECT_EQ(task->url(), "refresh://host.invalid/old?sig=1");
}

TEST_F(SourceRefreshTest, ValidatedRefreshSanitizesOptionsAndQueuesReplacement) {
    const auto id = add_paused_task(sensitive_options(dir_.path()));
    auto previous = engine_.get_task(id);
    ASSERT_NE(previous, nullptr);
    previous->set_file_info([&] {
        falcon::FileInfo info;
        info.resume_scope = "old-scope";
        info.total_size = 100;
        return info;
    }());

    handler_->on_validate = [](const auto&, const auto&, const auto&,
                               const falcon::DownloadOptions& sanitized,
                               const auto&, const auto&) {
        EXPECT_TRUE(sanitized.headers.empty());
        EXPECT_TRUE(sanitized.referer.empty());
        EXPECT_TRUE(sanitized.http_username.empty());
        EXPECT_TRUE(sanitized.http_password.empty());
        EXPECT_TRUE(sanitized.client_certificate.empty());
        EXPECT_TRUE(sanitized.client_private_key.empty());
        EXPECT_TRUE(sanitized.cookie_file.empty());
        EXPECT_TRUE(sanitized.cookie_jar.empty());
        EXPECT_EQ(sanitized.user_agent, falcon::DownloadOptions{}.user_agent);
        EXPECT_TRUE(sanitized.verify_ssl);
        falcon::RefreshPlan plan;
        plan.status = falcon::RefreshStatus::Validated;
        plan.stream = true;
        plan.info.url = "refresh://host.invalid/new?sig=2";
        plan.info.filename = "file.bin";
        plan.info.total_size = 100;
        plan.info.supports_resume = true;
        plan.info.resume_scope = "stream-scope";
        return plan;
    };

    EXPECT_EQ(engine_.refresh_task_url(id, replacement_, "aabbccdd"),
              falcon::RefreshStatus::Queued);
    EXPECT_EQ(handler_->validate_calls, 1);
    EXPECT_EQ(handler_->last_previous_url, "refresh://host.invalid/old?sig=1");
    EXPECT_EQ(handler_->last_replacement_url, replacement_);
    EXPECT_EQ(handler_->last_previous_scope, "old-scope");
    EXPECT_EQ(handler_->last_confirmed_sha256, "aabbccdd");
    EXPECT_EQ(handler_->last_output_path, previous->output_path());
    EXPECT_EQ(handler_->last_options.max_connections, 4u);

    auto replaced = engine_.get_task(id);
    ASSERT_NE(replaced, nullptr);
    EXPECT_NE(replaced, previous);
    EXPECT_EQ(replaced->url(), replacement_);
    EXPECT_EQ(replaced->options().max_connections, 1u);
    EXPECT_EQ(replaced->file_info().resume_scope, "stream-scope");
    EXPECT_TRUE(replaced->wait_for(std::chrono::seconds(5)));
    EXPECT_EQ(replaced->status(), falcon::TaskStatus::Completed);
    const auto session = handler_->session_parameters();
    EXPECT_EQ(session.url, replacement_);
    EXPECT_EQ(session.options.max_connections, 1u);
}

TEST_F(SourceRefreshTest, TaskMutatedDuringProbeIsBusy) {
    const auto id = add_paused_task(sensitive_options(dir_.path()));
    handler_->on_validate = [this, id](const auto&, const auto&, const auto&,
                                       const auto&, const auto&, const auto&) {
        // A concurrent resume changes generation/status while the probe runs.
        engine_.resume_task(id);
        falcon::RefreshPlan plan;
        plan.status = falcon::RefreshStatus::Validated;
        plan.info.total_size = 100;
        plan.info.resume_scope = "new-scope";
        return plan;
    };
    EXPECT_EQ(engine_.refresh_task_url(id, replacement_),
              falcon::RefreshStatus::Busy);
}

TEST_F(SourceRefreshTest, FailedTaskCanBeRefreshed) {
    const auto id = add_paused_task(sensitive_options(dir_.path()));
    auto task = engine_.get_task(id);
    ASSERT_NE(task, nullptr);
    task->set_status(falcon::TaskStatus::Failed);
    EXPECT_EQ(engine_.refresh_task_url(id, replacement_),
              falcon::RefreshStatus::Queued);
    auto replaced = engine_.get_task(id);
    ASSERT_NE(replaced, nullptr);
    EXPECT_EQ(replaced->url(), replacement_);
    EXPECT_TRUE(replaced->wait_for(std::chrono::seconds(5)));
    EXPECT_EQ(replaced->status(), falcon::TaskStatus::Completed);
}

}  // namespace
