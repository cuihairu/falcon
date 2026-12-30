// Verify that falcon_core can operate without falcon_protocols.
// This test must only be linked against falcon_core (no protocols).

#include <falcon/download_engine.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/protocol_registry.hpp>

#if FALCON_FAILURE_INJECTION
#include <falcon/detail/injection.hpp>
#endif

#include <gtest/gtest.h>

TEST(CoreIsolationTest, ProtocolRegistryWorksWithoutProtocols) {
    falcon::ProtocolRegistry registry;

    EXPECT_EQ(registry.handler_count(), 0u);
    EXPECT_EQ(registry.get_handler("http"), nullptr);
}

TEST(CoreIsolationTest, DownloadEngineCreatesWithoutProtocols) {
    falcon::DownloadEngine engine;

    // Without any protocol handler registered, add_task should throw
    // for an unsupported URL.
    EXPECT_THROW(static_cast<void>(engine.add_task("http://example.com/file.zip")),
                 falcon::UnsupportedProtocolException);
}

TEST(CoreIsolationTest, ProtocolRegistrySupportsManualRegistration) {
    falcon::ProtocolRegistry registry;

    class DummyHandler final : public falcon::IProtocolHandler {
    public:
        [[nodiscard]] std::string protocol_name() const override {
            return "dummy";
        }
        [[nodiscard]] std::vector<std::string> supported_schemes()
            const override {
            return {"dummy"};
        }
        [[nodiscard]] bool can_handle(const std::string& url) const override {
            return url.rfind("dummy://", 0) == 0;
        }
        [[nodiscard]] falcon::FileInfo get_file_info(
            const std::string& url,
            const falcon::DownloadOptions&) override {
            falcon::FileInfo info;
            info.url = url;
            return info;
        }
        void download(falcon::DownloadTask::Ptr,
                      falcon::IEventListener*) override {}
        void pause(falcon::DownloadTask::Ptr) override {}
        void resume(falcon::DownloadTask::Ptr,
                    falcon::IEventListener*) override {}
        void cancel(falcon::DownloadTask::Ptr) override {}
    };

    registry.register_handler(std::make_unique<DummyHandler>());
    EXPECT_EQ(registry.handler_count(), 1u);
    EXPECT_NE(registry.get_handler("dummy"), nullptr);
    EXPECT_TRUE(registry.supports_url("dummy://test"));
}

TEST(CoreIsolationTest, DownloadEngineStartsWithEmptyRegistryWithoutProtocols) {
    falcon::DownloadEngine engine;
    EXPECT_TRUE(engine.get_supported_protocols().empty());

    // With no capability policy installed, capability checks are permissive.
    EXPECT_EQ(engine.capability_policy(), nullptr);
    const auto decision = engine.query_capability({"protocol:http"});
    EXPECT_TRUE(decision.allowed);
    EXPECT_EQ(decision.reason_code, "allowed");
    EXPECT_EQ(decision.message, "no capability policy installed");
    EXPECT_STREQ(falcon::to_string(static_cast<falcon::TaskPriority>(99)), "Unknown");
    EXPECT_STREQ(falcon::TaskCancelledException().what(), "Task was cancelled");
}

#if FALCON_FAILURE_INJECTION
TEST(CoreIsolationTest, InjectionHitCountTracksInjectedFailures) {
    using falcon::detail::InjectPoint;
    using falcon::detail::ScopedInjection;
    using falcon::detail::inject_failure;
    using falcon::detail::injection_hit_count;

    const auto before = injection_hit_count(InjectPoint::OutputCommitFlush);
    {
        ScopedInjection injection(InjectPoint::OutputCommitFlush);
        EXPECT_TRUE(inject_failure(InjectPoint::OutputCommitFlush));
    }
    EXPECT_FALSE(inject_failure(InjectPoint::OutputCommitFlush));
    EXPECT_EQ(injection_hit_count(InjectPoint::OutputCommitFlush), before + 1);
}
#endif
