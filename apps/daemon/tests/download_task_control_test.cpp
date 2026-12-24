#include "../src/application/download_task_service.hpp"

#include <falcon/protocol_handler.hpp>
#include "legacy_test_session.hpp"
#include <gtest/gtest.h>

namespace {

class CancelCountingHandler final : public falcon::IProtocolHandler,
                             public falcon::test::LegacyTestHandlerMixin<CancelCountingHandler> {
public:
    std::string protocol_name() const override { return "test"; }
    std::vector<std::string> supported_schemes() const override { return {"control"}; }
    bool can_handle(const std::string& url) const override {
        return url.rfind("control://", 0) == 0;
    }
    falcon::FileInfo get_file_info(const std::string& url,
                                   const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "control.bin";
        return info;
    }
    void download(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
    void pause(falcon::DownloadTask::Ptr) override {}
    void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
    void cancel(falcon::DownloadTask::Ptr) override { ++cancel_calls; }

    int cancel_calls = 0;
};

TEST(DownloadTaskControlTest, ApplicationServiceCancelsExactlyOnce) {
    falcon::DownloadEngine engine;
    auto handler = std::make_unique<CancelCountingHandler>();
    auto* handler_observer = handler.get();
    engine.register_handler(std::move(handler));
    falcon::daemon::application::DownloadTaskService service(engine, nullptr);

    const auto task = engine.add_task("control://pending");
    ASSERT_NE(task, nullptr);
    const auto first = service.control_task(task->id(), falcon::TaskCommandKind::Cancel);
    EXPECT_TRUE(std::holds_alternative<falcon::TaskId>(first));
    EXPECT_EQ(task->status(), falcon::TaskStatus::Cancelled);
    // DLC-104i: cancel of native session tasks only goes through generation predicate, no legacy handler->cancel
    EXPECT_EQ(handler_observer->cancel_calls, 0);

    const auto repeated = service.control_task(task->id(), falcon::TaskCommandKind::Cancel);
    EXPECT_TRUE(std::holds_alternative<
        falcon::daemon::application::TaskControlError>(repeated));
    // DLC-104i: cancel of native session tasks only goes through generation predicate, no legacy handler->cancel
    EXPECT_EQ(handler_observer->cancel_calls, 0);
}

} // namespace
