#pragma once

// test:// blocking protocol handler shared by the MCP server test TUs.
// Verbatim from the pre-split single-file original (mcp_server_test.cpp);
// lives at global scope there and here (no anonymous namespace).

#include <falcon/download_task.hpp>
#include <falcon/protocol_handler.hpp>
#include <falcon/legacy_test_session.hpp>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

/// test:// 协议的阻塞 handler（json_rpc_storage_test.cpp 同款形态）。
/// 引擎不再自动装载内置协议（core 已无弱符号桩），测试二进制若未显式
/// 调用 falcon::register_builtin_protocol_handlers 就注册 0 个 handler，
/// 任何 http:// URL 都抛 UnsupportedProtocolException——注册自定义
/// handler 既有确定性又不依赖构建宏。download 阻塞至任务终态/暂停。
class BlockingTestHandler final : public falcon::IProtocolHandler,
                             public falcon::test::LegacyTestHandlerMixin<BlockingTestHandler> {
public:
    std::string protocol_name() const override { return "test"; }
    std::vector<std::string> supported_schemes() const override { return {"test"}; }
    bool can_handle(const std::string& url) const override {
        return url.rfind("test://", 0) == 0;
    }
    falcon::FileInfo get_file_info(const std::string& url,
                                   const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "lifecycle.bin";
        info.total_size = 1000;
        info.supports_resume = true;
        return info;
    }
    void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        running_.fetch_add(1);
        while (!task->is_finished() && task->status() != falcon::TaskStatus::Paused)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        running_.fetch_sub(1);
    }
    void pause(falcon::DownloadTask::Ptr task) override {
        task->set_status(falcon::TaskStatus::Paused);
    }
    void resume(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        task->set_status(falcon::TaskStatus::Downloading);
    }
    void cancel(falcon::DownloadTask::Ptr task) override {
        task->set_status(falcon::TaskStatus::Cancelled);
    }
    bool supports_resume() const override { return true; }

    void wait_until_idle() {
        while (running_.load() > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

private:
    std::atomic<int> running_{0};
};
