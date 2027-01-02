#include <falcon/download_engine.hpp>
#include <falcon/protocol_handler.hpp>
#include <falcon/task_control_service.hpp>

#include <gtest/gtest.h>

namespace {

class CancelCountingHandler final : public falcon::IProtocolHandler {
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

TEST(TaskControlServiceTest, ProcessLocalCancelIsDispatchedExactlyOnce) {
    falcon::DownloadEngine engine;
    auto handler = std::make_unique<CancelCountingHandler>();
    auto* observed_handler = handler.get();
    engine.register_handler(std::move(handler));
    falcon::TaskControlService controls(engine);

    const auto task = engine.add_task("control://pending");
    ASSERT_NE(task, nullptr);
    EXPECT_EQ(controls.execute(task->id(), falcon::TaskCommandKind::Cancel),
              falcon::TaskControlResult::Applied);
    EXPECT_EQ(task->status(), falcon::TaskStatus::Cancelled);
    EXPECT_EQ(observed_handler->cancel_calls, 1);

    EXPECT_EQ(controls.execute(task->id(), falcon::TaskCommandKind::Cancel),
              falcon::TaskControlResult::Rejected);
    EXPECT_EQ(observed_handler->cancel_calls, 1);
    EXPECT_EQ(controls.execute(task->id(), falcon::TaskCommandKind::Start),
              falcon::TaskControlResult::Unsupported);
}

} // namespace
