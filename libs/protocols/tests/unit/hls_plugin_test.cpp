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
#include <vector>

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

TEST_F(HLSPluginTest, ParsesMasterPlaylistVariantsAndSelectsQuality) {
    constexpr char body[] =
        "#EXTM3U\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360,"
        "CODECS=\"avc1.42e01e,mp4a.40.2\",NAME=low\n"
        "low/index.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=2400000,RESOLUTION=1280x720,NAME=high\n"
        "/high/index.m3u8\n";
    const auto playlist = falcon::protocols::parse_hls_playlist(
        body, "http://example.com/v/master.m3u8");

    EXPECT_TRUE(playlist.is_master);
    EXPECT_TRUE(playlist.segments.empty());
    ASSERT_EQ(playlist.variants.size(), 2u);
    EXPECT_EQ(playlist.variants[0].url, "http://example.com/v/low/index.m3u8");
    EXPECT_EQ(playlist.variants[0].bandwidth, 800000u);
    EXPECT_EQ(playlist.variants[0].width, 640u);
    EXPECT_EQ(playlist.variants[0].height, 360u);
    EXPECT_EQ(playlist.variants[0].codecs, "avc1.42e01e,mp4a.40.2");
    EXPECT_EQ(playlist.variants[1].url, "http://example.com/high/index.m3u8");
    EXPECT_EQ(playlist.variants[1].name, "high");

    EXPECT_EQ(falcon::protocols::select_hls_variant_index(playlist, "auto"), 1u);
    EXPECT_EQ(falcon::protocols::select_hls_variant_index(playlist, "best"), 1u);
    EXPECT_EQ(falcon::protocols::select_hls_variant_index(playlist, "worst"), 0u);
    EXPECT_EQ(falcon::protocols::select_hls_variant_index(playlist, "640x360"), 0u);
    EXPECT_EQ(falcon::protocols::select_hls_variant_index(playlist, "1"), 1u);
    EXPECT_THROW(falcon::protocols::select_hls_variant_index(playlist, "4k"),
                 std::runtime_error);
}

TEST_F(HLSPluginTest, ProtocolHintRoutesExtensionlessHlsManifest) {
    ProtocolRegistry registry;
    registry.register_handler(std::make_unique<HLSHandler>());
    const std::string url = "http://example.com/manifest?id=42";
    EXPECT_EQ(registry.get_handler_for_url(url), nullptr);
    auto* chosen = registry.get_handler_for_url(url, "hls");
    ASSERT_NE(chosen, nullptr);
    EXPECT_EQ(chosen->protocol_name(), "hls");
}

TEST_F(HLSPluginTest, MasterPlaylistSessionFetchesSelectedVariantMediaPlaylist) {
    const auto directory = std::filesystem::temp_directory_path() /
        ("falcon-hls-master-" + std::to_string(std::chrono::steady_clock::now()
            .time_since_epoch().count()));
    std::filesystem::create_directories(directory);
    const auto output = directory / "master.ts";
    std::atomic<unsigned> master_requests{0};
    std::atomic<unsigned> low_manifest_requests{0};
    std::atomic<unsigned> high_manifest_requests{0};
    HLSHandler handler([&](const std::string& url,
                           const falcon::protocols::HlsTransferSession::ChunkSink& sink,
                           const falcon::protocols::HlsTransferSession::Cancelled& cancelled) {
        ASSERT_FALSE(cancelled());
        if (ends_with(url, "master.m3u8")) {
            ++master_requests;
            constexpr char body[] =
                "#EXTM3U\n"
                "#EXT-X-STREAM-INF:BANDWIDTH=2400000,RESOLUTION=1280x720,NAME=high\n"
                "high.m3u8\n"
                "#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360,NAME=low\n"
                "low.m3u8\n";
            ASSERT_TRUE(sink(reinterpret_cast<const std::uint8_t*>(body),
                             sizeof(body) - 1));
            return;
        }
        if (ends_with(url, "low.m3u8")) {
            ++low_manifest_requests;
            constexpr char body[] =
                "#EXTM3U\n#EXTINF:1,low\nlow.ts\n#EXT-X-ENDLIST\n";
            ASSERT_TRUE(sink(reinterpret_cast<const std::uint8_t*>(body),
                             sizeof(body) - 1));
            return;
        }
        if (ends_with(url, "high.m3u8")) {
            ++high_manifest_requests;
            return;
        }
        ASSERT_TRUE(ends_with(url, "low.ts"));
        constexpr char payload[] = "LOW";
        ASSERT_TRUE(sink(reinterpret_cast<const std::uint8_t*>(payload),
                         sizeof(payload) - 1));
    });

    TransferSessionParameters parameters;
    parameters.task = TaskKey{"hls-test", 9};
    parameters.generation = 3;
    parameters.url = "http://localhost/v/master.m3u8";
    parameters.output_path = output.string();
    parameters.options.hls_quality = "worst";
    auto session = handler.create_session(parameters);
    class Sink final : public TransferEventSink {
    public:
        bool publish(const TransferEvent&) override { return true; }
    } sink;
    TransferEventEmitter events(parameters.task, parameters.generation, sink);
    TransferWriteBarrier writes;
    session->run(events, writes, [] { return false; });

    std::ifstream result(output, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(result)), {});
    EXPECT_EQ(bytes, "LOW");
    EXPECT_EQ(master_requests.load(), 1u);
    EXPECT_EQ(low_manifest_requests.load(), 1u);
    EXPECT_EQ(high_manifest_requests.load(), 0u);
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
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

TEST_F(HLSPluginTest, MediaSegmentsUseSharedBudgetsExactlyOnce) {
    const auto directory = std::filesystem::temp_directory_path() /
        ("falcon-hls-budget-" + std::to_string(std::chrono::steady_clock::now()
            .time_since_epoch().count()));
    std::filesystem::create_directories(directory);
    auto flows = std::make_shared<falcon::DataFlowBudget>(4, 4, 2);
    auto pending = std::make_shared<falcon::PendingWriteBudget>(8, 4);
    auto bandwidth = std::make_shared<falcon::BandwidthBudget>(0, 1024);
    std::atomic<unsigned> first_requests{0};
    std::atomic<unsigned> second_requests{0};
    std::atomic<std::size_t> peak_flows{0};
    HLSHandler handler([&](const std::string& url,
                           const falcon::protocols::HlsTransferSession::ChunkSink& sink,
                           const falcon::protocols::HlsTransferSession::Cancelled& cancelled) {
        if (ends_with(url, "playlist.m3u8")) {
            constexpr char body[] =
                "#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:5\n#EXTINF:1,a\na.ts\n"
                "#EXTINF:1,b\nb.ts\n#EXT-X-ENDLIST\n";
            ASSERT_TRUE(sink(reinterpret_cast<const std::uint8_t*>(body), sizeof(body) - 1));
            return;
        }
        auto observed = peak_flows.load();
        while (observed < flows->active() &&
               !peak_flows.compare_exchange_weak(observed, flows->active())) {}
        const std::string payload = ends_with(url, "a.ts") ? "abc" : "defg";
        if (ends_with(url, "a.ts")) ++first_requests;
        else ++second_requests;
        ASSERT_FALSE(cancelled());
        ASSERT_TRUE(sink(reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()));
    });

    TransferSessionParameters parameters;
    parameters.task = TaskKey{"hls-test", 4};
    parameters.generation = 2;
    parameters.url = "http://localhost/media/playlist.m3u8";
    parameters.output_path = (directory / "budgeted.ts").string();
    parameters.max_connections = 2;
    parameters.flow_budget = flows;
    parameters.write_buffer_budget = pending;
    parameters.bandwidth_budget = bandwidth;
    auto session = handler.create_session(parameters);
    EXPECT_TRUE(session->capabilities().per_flow_budget);
    EXPECT_TRUE(session->capabilities().pending_write_backpressure);
    class Sink final : public TransferEventSink {
    public:
        bool publish(const TransferEvent&) override { return true; }
    } sink;
    TransferEventEmitter events(parameters.task, parameters.generation, sink);
    TransferWriteBarrier writes;
    session->run(events, writes, [] { return false; });

    EXPECT_EQ(first_requests.load(), 1u);
    EXPECT_EQ(second_requests.load(), 1u);
    EXPECT_GE(peak_flows.load(), 1u);
    EXPECT_LE(pending->peak_bytes(), pending->limit_bytes());
    EXPECT_EQ(flows->active(), 0u);
    const std::string playlist =
        "#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:5\n#EXTINF:1,a\na.ts\n"
        "#EXTINF:1,b\nb.ts\n#EXT-X-ENDLIST\n";
    EXPECT_EQ(bandwidth->consumed_bytes(), playlist.size() + 7u);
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
    bool segment_request_started = false;
    auto flows = std::make_shared<falcon::DataFlowBudget>(2, 2, 2);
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
        {
            std::lock_guard<std::mutex> lock(mutex);
            segment_request_started = true;
        }
        segment_ready.notify_one();
        while (!cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    });

    TransferSessionParameters parameters;
    parameters.task = TaskKey{"hls-test", 2};
    parameters.generation = 1;
    parameters.url = "http://localhost/live.m3u8";
    parameters.output_path = (directory / "live.ts").string();
    parameters.flow_budget = flows;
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
                                       [&] { return segment_request_started; });
    }
    EXPECT_EQ(flows->active(), 1u);
    cancelled.store(true);
    runner.join();
    ASSERT_TRUE(ready);
    EXPECT_EQ(playlist_requests.load(), 1u);
    EXPECT_EQ(flows->active(), 0u);
    EXPECT_FALSE(std::filesystem::exists(parameters.output_path));
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
}

TEST(HlsOptionsForUrl, DropsCredentialsAcrossOrigins) {
    DownloadOptions options;
    options.headers["Authorization"] = "Bearer secret";
    options.http_username = "user";
    options.http_password = "pass";
    options.referer = "https://origin.example/page";
    options.cookie_file = "cookies.txt";
    options.cookie_jar = "jar.txt";
    options.client_certificate = "cert.pem";
    options.client_private_key = "key.pem";

    const std::string source_origin = "https://origin.example";
    const auto same = falcon::protocols::hls_options_for_url(
        "https://origin.example/seg.ts", source_origin, options);
    EXPECT_EQ(same.headers.size(), 1u);
    EXPECT_EQ(same.http_username, "user");
    EXPECT_EQ(same.cookie_file, "cookies.txt");

    const auto cross = falcon::protocols::hls_options_for_url(
        "https://cdn.other.example/seg.ts", source_origin, options);
    EXPECT_TRUE(cross.headers.empty());
    EXPECT_TRUE(cross.http_username.empty());
    EXPECT_TRUE(cross.http_password.empty());
    EXPECT_TRUE(cross.referer.empty());
    EXPECT_TRUE(cross.cookie_file.empty());
    EXPECT_TRUE(cross.cookie_jar.empty());
    EXPECT_TRUE(cross.client_certificate.empty());
    EXPECT_TRUE(cross.client_private_key.empty());
    EXPECT_EQ(cross.hls_quality, options.hls_quality);
}

TEST_F(HLSPluginTest, LiveRecordingSavesSegmentsWhenStopped) {
    const auto directory = std::filesystem::temp_directory_path() /
        ("falcon-hls-record-" + std::to_string(std::chrono::steady_clock::now()
            .time_since_epoch().count()));
    std::filesystem::create_directories(directory);
    std::atomic<unsigned> playlist_requests{0};
    std::mutex mutex;
    std::condition_variable second_request;
    HLSHandler handler([&](const std::string& url,
                           const falcon::protocols::HlsTransferSession::ChunkSink& sink,
                           const falcon::protocols::HlsTransferSession::Cancelled&) {
        if (url.find(".m3u8") != std::string::npos) {
            constexpr char body[] =
                "#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXT-X-MEDIA-SEQUENCE:42\n"
                "part-42.ts\n";
            EXPECT_TRUE(sink(reinterpret_cast<const std::uint8_t*>(body), sizeof(body) - 1));
            const auto count = ++playlist_requests;
            if (count >= 2) second_request.notify_all();
            return;
        }
        constexpr char segment[] = "LIVE";
        EXPECT_TRUE(sink(reinterpret_cast<const std::uint8_t*>(segment),
                         sizeof(segment) - 1));
    });

    TransferSessionParameters parameters;
    parameters.task = TaskKey{"hls-test", 3};
    parameters.generation = 1;
    parameters.url = "http://localhost/live.m3u8";
    parameters.output_path = (directory / "live.ts").string();
    parameters.options.hls_live_recording = true;
    auto session = handler.create_session(parameters);
    class Sink final : public TransferEventSink {
    public:
        bool publish(const TransferEvent& event) override {
            events.push_back(event.kind);
            return true;
        }
        std::vector<TransferEventKind> events;
    } sink;
    TransferEventEmitter events(parameters.task, parameters.generation, sink);
    TransferWriteBarrier writes;
    std::atomic<bool> cancelled{false};
    std::thread runner([&] {
        session->run(events, writes, [&] { return cancelled.load(); });
    });
    bool polled_again = false;
    {
        std::unique_lock<std::mutex> lock(mutex);
        polled_again = second_request.wait_for(lock, std::chrono::seconds(5),
                                              [&] { return playlist_requests.load() >= 2; });
    }
    cancelled.store(true);
    runner.join();

    ASSERT_TRUE(polled_again);
    ASSERT_TRUE(std::filesystem::exists(parameters.output_path));
    std::ifstream result(parameters.output_path, std::ios::binary);
    const std::string body((std::istreambuf_iterator<char>(result)), {});
    EXPECT_EQ(body, "LIVE");
    EXPECT_NE(std::find(sink.events.begin(), sink.events.end(),
                        TransferEventKind::OutputReady), sink.events.end());
    EXPECT_EQ(std::find(sink.events.begin(), sink.events.end(),
                        TransferEventKind::Completed), sink.events.end());
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
}
