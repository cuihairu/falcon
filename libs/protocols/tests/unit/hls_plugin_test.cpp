/**
 * @file hls_plugin_test.cpp
 * @brief HLS 流媒体协议插件测试
 *
 * 测试对象是 IProtocolHandler 公开接口面：协议名/协议簇/URL 识别/
 * get_file_info 占位契约（流媒体需解析播放列表才知名字与大小）/
 * 未知任务的 pause/cancel 安全空操作 / 注册表路由。
 * 播放列表下载与段合并是私有网络路径，此处只测可离线观测的契约。
 * @date 2026-10-10
 */

#include <gtest/gtest.h>

#include "hls_plugin.hpp"

#include <falcon/download_task.hpp>
#include <falcon/protocol_registry.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

using falcon::DownloadOptions;
using falcon::DownloadTask;
using falcon::ProtocolRegistry;
using falcon::TaskKey;
using falcon::TransferEvent;
using falcon::TransferEventEmitter;
using falcon::TransferEventKind;
using falcon::TransferEventSink;
using falcon::TransferSessionParameters;
using falcon::TransferWriteBarrier;
using falcon::protocols::HLSHandler;

namespace {

bool ends_with(const std::string& value, const std::string& suffix) {
    return value.size() >= suffix.size() &&
           value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::shared_ptr<DownloadTask> make_task(uint64_t id, const std::string& url) {
    return std::make_shared<DownloadTask>(id, url, DownloadOptions{});
}

}  // namespace

class HLSPluginTest : public ::testing::Test {
protected:
    HLSHandler handler_;
};

TEST_F(HLSPluginTest, ProtocolName) {
    EXPECT_EQ(handler_.protocol_name(), "hls");
}

TEST_F(HLSPluginTest, SupportedSchemes) {
    auto schemes = handler_.supported_schemes();
    for (const char* expected : {"http", "https"}) {
        EXPECT_NE(std::find(schemes.begin(), schemes.end(),
                            std::string(expected)),
                  schemes.end())
            << "missing scheme: " << expected;
    }
}

TEST_F(HLSPluginTest, CanHandleMatrix) {
    EXPECT_TRUE(handler_.can_handle("http://example.com/video.m3u8"));
    EXPECT_FALSE(handler_.can_handle("http://example.com/stream.mpd"));
    // 宽松匹配：任意位置含 m3u8 子串即可
    EXPECT_TRUE(handler_.can_handle("http://m3u8.example.com/file"));
    EXPECT_FALSE(handler_.can_handle("http://example.com/file.zip"));
    EXPECT_FALSE(handler_.can_handle("http://example.com/file?dash"));
    EXPECT_FALSE(handler_.can_handle("ftp://example.com/file.bin"));
}

TEST_F(HLSPluginTest, GetFileInfoUsesPlaceholderContract) {
    const std::string url = "http://example.com/video.m3u8";
    auto info = handler_.get_file_info(url, DownloadOptions{});
    EXPECT_EQ(info.url, url);
    // 总大小需解析播放列表才知道；不支持重用半成品断点
    EXPECT_EQ(info.filename, "stream");
    EXPECT_EQ(info.total_size, 0u);
    EXPECT_FALSE(info.supports_resume);
}

TEST_F(HLSPluginTest, GetFileInfoNeverThrows) {
    // 识别不依赖解析成功：非流媒体 URL 也不抛（can_handle 为 false 时
    // 不会被路由到本 handler，但直接调用的契约仍是占位返回）
    EXPECT_NO_THROW({
        // 返回值带 [[nodiscard]]，赋值保持"被使用"
        auto info = handler_.get_file_info("http://example.com/file.zip",
                                           DownloadOptions{});
        (void)info;
    });
}

TEST_F(HLSPluginTest, PauseAndCancelUnknownTaskAreSafeNoOps) {
    auto task = make_task(987654321u, "http://example.com/video.m3u8");
    EXPECT_NO_THROW(handler_.pause(task));
    EXPECT_NO_THROW(handler_.resume(task, nullptr));
    EXPECT_NO_THROW(handler_.cancel(task));
}

TEST_F(HLSPluginTest, SupportsResumeAndPriority) {
    EXPECT_FALSE(handler_.supports_resume());
    EXPECT_EQ(handler_.priority(), 45);
}

TEST_F(HLSPluginTest, RegistryRoutesHlsUrlsToHandler) {
    ProtocolRegistry registry;
    registry.register_handler(std::make_unique<HLSHandler>());
    EXPECT_EQ(
        registry.get_handler_for_url("http://example.com/video.m3u8")
            ->protocol_name(),
        "hls");
    EXPECT_EQ(registry.get_handler_for_url("http://example.com/file.zip"),
              nullptr);
}

TEST_F(HLSPluginTest, NativeSessionWritesOutOfOrderResponsesInPlaylistOrder) {
    const auto directory = std::filesystem::temp_directory_path() /
        ("falcon-hls-session-" + std::to_string(std::chrono::steady_clock::now()
            .time_since_epoch().count()));
    std::filesystem::create_directories(directory);
    const auto output = directory / "ordered.ts";

    HLSHandler handler([](const std::string& url,
                          const falcon::protocols::HlsTransferSession::ChunkSink& sink,
                          const falcon::protocols::HlsTransferSession::Cancelled& cancelled) {
        if (ends_with(url, "playlist.m3u8")) {
            constexpr char playlist[] =
                "#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXTINF:1,first\n"
                "first.ts\n#EXTINF:1,second\nsecond.ts\n#EXT-X-ENDLIST\n";
            ASSERT_TRUE(sink(reinterpret_cast<const std::uint8_t*>(playlist),
                              sizeof(playlist) - 1));
            return;
        }
        if (ends_with(url, "first.ts")) std::this_thread::sleep_for(std::chrono::milliseconds(30));
        ASSERT_FALSE(cancelled());
        const std::string payload = ends_with(url, "first.ts") ? "FIRST" : "SECOND";
        ASSERT_TRUE(sink(reinterpret_cast<const std::uint8_t*>(payload.data()),
                          payload.size()));
    });

    TransferSessionParameters parameters;
    parameters.task = TaskKey{"hls-test", 1};
    parameters.generation = 7;
    parameters.url = "http://localhost/live/playlist.m3u8";
    parameters.output_path = output.string();
    parameters.max_connections = 2;
    auto session = handler.create_session(parameters);
    EXPECT_FALSE(session->capabilities().per_flow_budget);
    EXPECT_FALSE(session->capabilities().pending_write_backpressure);

    class Sink final : public TransferEventSink {
    public:
        bool publish(const TransferEvent& event) override {
            events.push_back(event);
            return true;
        }
        std::vector<TransferEvent> events;
    } sink;
    TransferEventEmitter events(parameters.task, parameters.generation, sink);
    TransferWriteBarrier writes;
    session->run(events, writes, [] { return false; });

    std::ifstream file(output, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(file)), {});
    EXPECT_EQ(bytes, "FIRSTSECOND");
    ASSERT_FALSE(sink.events.empty());
    EXPECT_EQ(sink.events.back().kind, TransferEventKind::Completed);
    EXPECT_EQ(sink.events.back().downloaded, 11u);
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
}

TEST_F(HLSPluginTest, DefaultFetcherReadsLocalPlaylistAndSegments) {
    const auto directory = std::filesystem::temp_directory_path() /
        ("falcon-hls-local-" + std::to_string(std::chrono::steady_clock::now()
            .time_since_epoch().count()));
    std::filesystem::create_directories(directory);
    const auto playlist = directory / "local.m3u8";
    const auto output = directory / "local.ts";
    {
        std::ofstream file(playlist, std::ios::binary);
        file << "#EXTM3U\n#EXTINF:1,part\npart.ts\n#EXT-X-ENDLIST\n";
    }
    {
        std::ofstream file(directory / "part.ts", std::ios::binary);
        file << "LOCAL";
    }

    TransferSessionParameters parameters;
    parameters.task = TaskKey{"hls-test", 3};
    parameters.generation = 1;
    parameters.url = "file:///" + playlist.generic_string();
    parameters.output_path = output.string();
    auto session = HLSHandler{}.create_session(parameters);
    class Sink final : public TransferEventSink {
    public:
        bool publish(const TransferEvent& event) override {
            last = event.kind;
            return true;
        }
        TransferEventKind last = TransferEventKind::Preparing;
    } sink;
    TransferEventEmitter events(parameters.task, parameters.generation, sink);
    TransferWriteBarrier writes;
    session->run(events, writes, [] { return false; });

    std::ifstream result(output, std::ios::binary);
    const std::string body((std::istreambuf_iterator<char>(result)), {});
    EXPECT_EQ(body, "LOCAL");
    EXPECT_EQ(sink.last, TransferEventKind::Completed);
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
}

TEST_F(HLSPluginTest, CancellingLiveSessionStopsPlaylistPolling) {
    const auto directory = std::filesystem::temp_directory_path() /
        ("falcon-hls-live-" + std::to_string(std::chrono::steady_clock::now()
            .time_since_epoch().count()));
    std::filesystem::create_directories(directory);
    std::atomic<unsigned> playlist_requests{0};
    std::mutex mutex;
    std::condition_variable segment_ready;
    bool downloaded_segment = false;
    HLSHandler handler([&](const std::string& url,
                           const falcon::protocols::HlsTransferSession::ChunkSink& sink,
                           const falcon::protocols::HlsTransferSession::Cancelled& cancelled) {
        if (url.find(".m3u8") != std::string::npos) {
            ++playlist_requests;
            constexpr char body[] =
                "#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXT-X-MEDIA-SEQUENCE:42\n"
                "part-42.ts\n";
            ASSERT_TRUE(sink(reinterpret_cast<const std::uint8_t*>(body), sizeof(body) - 1));
            return;
        }
        constexpr char payload[] = "LIVE";
        ASSERT_FALSE(cancelled());
        ASSERT_TRUE(sink(reinterpret_cast<const std::uint8_t*>(payload), sizeof(payload) - 1));
        {
            std::lock_guard<std::mutex> lock(mutex);
            downloaded_segment = true;
        }
        segment_ready.notify_one();
    });

    TransferSessionParameters parameters;
    parameters.task = TaskKey{"hls-test", 2};
    parameters.generation = 1;
    parameters.url = "http://localhost/live.m3u8";
    parameters.output_path = (directory / "live.ts").string();
    auto session = handler.create_session(parameters);
    class Sink final : public TransferEventSink {
    public:
        bool publish(const TransferEvent&) override { return true; }
    } sink;
    TransferEventEmitter events(parameters.task, parameters.generation, sink);
    TransferWriteBarrier writes;
    std::atomic<bool> cancelled{false};
    std::thread runner([&] {
        session->run(events, writes, [&] { return cancelled.load(); });
    });
    bool ready = false;
    {
        std::unique_lock<std::mutex> lock(mutex);
        ready = segment_ready.wait_for(lock, std::chrono::seconds(3),
                                       [&] { return downloaded_segment; });
    }
    cancelled.store(true);
    runner.join();
    ASSERT_TRUE(ready);
    EXPECT_EQ(playlist_requests.load(), 1u);
    EXPECT_FALSE(std::filesystem::exists(parameters.output_path));
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
}
