/**
 * @file flashget_plugin_test.cpp
 * @brief 快车 (FlashGet) 协议插件测试
 *
 * 测试对象是 IProtocolHandler 公开接口面：协议名/协议簇/URL 识别/
 * get_file_info 解析（fg:// 短格式直发 URL 解码、flashget:// Base64 与
 * 成对 [FLASHGET] 标记、&ref= 引用页剥离、非原站 URL 明确拒绝）/
 * 未知任务的 pause/cancel 安全空操作 / 注册表路由 / 包装链接经共用任务
 * 入口（DownloadEngine + 内建注册表）落到本地源的端到端下载。
 * 解码函数是私有实现，只能经由 get_file_info 的抛错语义观测。
 * @date 2026-10-10
 */

#include <gtest/gtest.h>

#include <functional>
#include <vector>

#include "flashget_plugin.hpp"
#include "scripted_http_server.hpp"

#include <falcon/download_engine.hpp>
#include <falcon/download_task.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/protocols/builtin_handlers.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>

using falcon::DownloadOptions;
using falcon::DownloadTask;
using falcon::InvalidURLException;
using falcon::ProtocolRegistry;
using falcon::protocols::FlashGetHandler;
using falcon::UnsupportedProtocolException;
using falcon::TransferEventEmitter;
using falcon::TransferEventGate;
using falcon::TransferEventKind;
using falcon::TransferSession;
using falcon::TransferSessionParameters;
using falcon::TransferWriteBarrier;
using falcon::ITransferSessionProvider;

namespace {

// flashget Base64（带 [FLASHGET] 前缀）：base64("[FLASHGET]http://example.com/file.zip")
constexpr const char* kFlashGetBase64Url =
    "flashget://W0ZMQVNIR0VUXWh0dHA6Ly9leGFtcGxlLmNvbS9maWxlLnppcA==";
// base64("http://example.com")：用于 &ref= 剥离场景
constexpr const char* kFlashGetRefUrl =
    "flashget://aHR0cDovL2V4YW1wbGUuY29t&ref=http://example.com/page";

std::shared_ptr<DownloadTask> make_task(uint64_t id, const std::string& url) {
    return std::make_shared<DownloadTask>(id, url, DownloadOptions{});
}

// get_file_info 返回值带 [[nodiscard]]，EXPECT_THROW 直接收表达式会触发
// 弃用告警；经 lambda 转发让返回值保持"被使用"
template <typename F>
void expect_invalid_url(F&& call) {
    EXPECT_THROW(call(), InvalidURLException);
}

// 测试侧自持编码器，不依赖 OpenSSL（编码面与插件解码面互为镜像，逐字节
// 可验）。按 3 字节分组直写，避开位缓冲实现里「尾部不足 3 字节」的移位陷阱。
constexpr char kBase64Chars[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(const std::string& in) {
    std::string out;
    out.reserve(((in.size() + 2) / 3) * 4);
    const auto at = [&](std::size_t i) {
        return static_cast<unsigned char>(in[i]);
    };
    std::size_t i = 0;
    for (; i + 3 <= in.size(); i += 3) {
        const unsigned a = at(i), b = at(i + 1), c = at(i + 2);
        out += kBase64Chars[a >> 2];
        out += kBase64Chars[((a & 0x03) << 4) | (b >> 4)];
        out += kBase64Chars[((b & 0x0f) << 2) | (c >> 6)];
        out += kBase64Chars[c & 0x3f];
    }
    const std::size_t rem = in.size() - i;
    if (rem == 1) {
        const unsigned a = at(i);
        out += kBase64Chars[a >> 2];
        out += kBase64Chars[(a & 0x03) << 4];
        out += "==";
    } else if (rem == 2) {
        const unsigned a = at(i), b = at(i + 1);
        out += kBase64Chars[a >> 2];
        out += kBase64Chars[((a & 0x03) << 4) | (b >> 4)];
        out += kBase64Chars[(b & 0x0f) << 2];
        out += '=';
    }
    return out;
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

// 服务器侧看到的（最后一个）以 path 开头的原始请求目标——记录保留
// 原样含 query，供「转义与参数逐字节保持」断言
std::string last_request_target(falcon::testscripts::ScriptedHttpServer& server,
                                const std::string& path_prefix) {
    std::string target;
    for (const auto& r : server.requests()) {
        if (r.path.rfind(path_prefix, 0) == 0) {
            target = r.path;
        }
    }
    return target;
}

}  // namespace

class FlashGetPluginTest : public ::testing::Test {
protected:
    FlashGetHandler handler_;
};

TEST_F(FlashGetPluginTest, ProtocolName) {
    EXPECT_EQ(handler_.protocol_name(), "flashget");
}

TEST_F(FlashGetPluginTest, SupportedSchemes) {
    auto schemes = handler_.supported_schemes();
    EXPECT_NE(std::find(schemes.begin(), schemes.end(), std::string("flashget")),
              schemes.end());
    EXPECT_NE(std::find(schemes.begin(), schemes.end(), std::string("fg")),
              schemes.end());
}

TEST_F(FlashGetPluginTest, CanHandleMatrix) {
    EXPECT_TRUE(handler_.can_handle("flashget://QUFB"));
    EXPECT_TRUE(handler_.can_handle("fg://http://example.com/file.zip"));
    EXPECT_FALSE(handler_.can_handle("http://example.com/file.zip"));
    EXPECT_FALSE(handler_.can_handle("qqdl://QUFB"));
    EXPECT_FALSE(handler_.can_handle(""));
}

TEST_F(FlashGetPluginTest, GetFileInfoShortFgForm) {
    // fg:// 短格式：载荷就是 URL 本身（仅做 URL 解码）
    const std::string url = "fg://http%3A%2F%2Fexample.com%2Ffile.zip";
    auto info = handler_.get_file_info(url, DownloadOptions{});
    EXPECT_EQ(info.url, url);
    EXPECT_EQ(info.filename, "download");
    EXPECT_EQ(info.total_size, 0u);
    EXPECT_TRUE(info.supports_resume);
}

TEST_F(FlashGetPluginTest, GetFileInfoBase64Form) {
    auto info = handler_.get_file_info(kFlashGetBase64Url, DownloadOptions{});
    EXPECT_EQ(info.url, kFlashGetBase64Url);
    EXPECT_EQ(info.filename, "download");
    EXPECT_EQ(info.total_size, 0u);
}

TEST_F(FlashGetPluginTest, GetFileInfoStripsRefParam) {
    // &ref= 之后的引用页参数在解码前剥离，Base64 载荷照常解码
    auto info = handler_.get_file_info(kFlashGetRefUrl, DownloadOptions{});
    EXPECT_EQ(info.url, kFlashGetRefUrl);
    EXPECT_EQ(info.filename, "download");
}

TEST_F(FlashGetPluginTest, GetFileInfoRejectsMalformedUrls) {
    // 空载荷不匹配 ^(flashget|fg)://(.+)$
    expect_invalid_url(
        [&] { return handler_.get_file_info("flashget://", DownloadOptions{}); });
    expect_invalid_url(
        [&] { return handler_.get_file_info("fg://", DownloadOptions{}); });
    // 非 flashget/fg 前缀整体拒绝
    expect_invalid_url([&] {
        return handler_.get_file_info("http://example.com/file.zip",
                                       DownloadOptions{});
    });
}

TEST_F(FlashGetPluginTest, PauseAndCancelUnknownTaskAreSafeNoOps) {
    auto task = make_task(987654321u, kFlashGetBase64Url);
    EXPECT_NO_THROW(handler_.pause(task));
    EXPECT_NO_THROW(handler_.resume(task, nullptr));
    EXPECT_NO_THROW(handler_.cancel(task));
}

TEST_F(FlashGetPluginTest, SupportsResumeAndPriority) {
    EXPECT_TRUE(handler_.supports_resume());
    EXPECT_EQ(handler_.priority(), 35);
}

TEST_F(FlashGetPluginTest, RegistryRoutesFlashGetUrlsToHandler) {
    ProtocolRegistry registry;
    registry.register_handler(std::make_unique<FlashGetHandler>());
    EXPECT_EQ(registry.get_handler_for_url(kFlashGetBase64Url)->protocol_name(),
              "flashget");
    EXPECT_EQ(registry.get_handler_for_url("ftp://example.com/file.zip"),
              nullptr);
}

//==============================================================================
// LINK-006：解码产物必须是受支持的原站 URL——纯 Base64 垃圾与 fg:// 非法
// 载荷明确拒绝；成对 [FLASHGET] 标记（真实快车格式）完整剥除。
//==============================================================================

TEST_F(FlashGetPluginTest, GetFileInfoRejectsNonUrlPayloads) {
    // Base64 解码成功但不含原站 URL（base64("hello world")）
    expect_invalid_url([&] {
        return handler_.get_file_info(
            std::string("flashget://") + base64_encode("hello world"),
            DownloadOptions{});
    });
    // fg:// 短格式载荷不是 URL
    expect_invalid_url(
        [&] { return handler_.get_file_info("fg://not-a-url", DownloadOptions{}); });
}

TEST_F(FlashGetPluginTest, RejectsRecursivePrivateLinkPayload) {
    const std::string nested =
        "flashget://" + base64_encode("[FLASHGET]http://example.com/file.zip");
    expect_invalid_url([&] {
        return handler_.get_file_info(
            "flashget://" + base64_encode("[FLASHGET]" + nested),
            DownloadOptions{});
    });
}

TEST_F(FlashGetPluginTest, StripsPairedFlashGetMarkers) {
    // 真实快车格式：base64("[FLASHGET]" + url + "[FLASHGET]")，前后标记
    // 成对剥除（既有 GetFileInfoBase64Form 只覆盖了前缀）
    auto info = handler_.get_file_info(
        std::string("flashget://") +
            base64_encode("[FLASHGET]http://example.com/file.zip[FLASHGET]"),
        DownloadOptions{});
    EXPECT_EQ(info.filename, "download");
    EXPECT_TRUE(info.supports_resume);
}

//==============================================================================
// LINK-006：flashget:// 与 fg:// 包装链接经桌面/CLI/daemon 共用的任务
// 入口（DownloadEngine + 内建注册表）在本地 HTTP 源下载成功，成品与源
// 内容逐字节一致；query 参数（含字面 +）原样到达源。
//==============================================================================

TEST_F(FlashGetPluginTest, WrappedLinkDownloadsThroughSharedEntry) {
    using falcon::testscripts::FakeResponse;
    using falcon::testscripts::ScriptedHttpServer;
    using falcon::testscripts::TempDir;

    ScriptedHttpServer server;
    server.start();

    // 内建注册表须含 http 处理器承接解码后的内层 URL（libcurl 缺失时
    // 编译期裁剪）——无 http 则委托链无从走完，跳过而非误报失败
    {
        ProtocolRegistry probe;
        falcon::register_builtin_protocol_handlers(probe);
        if (probe.get_handler_for_url(server.url("/wrapped.bin")) == nullptr) {
            server.stop();
            GTEST_SKIP() << "HTTP plugin not compiled in; cannot exercise "
                            "wrapped-link delegation";
        }
    }

    const std::string body = "flashget wrapped-link payload\n";
    server.set_response("/wrapped.bin",
                        FakeResponse{200, "OK", {}, body, false, {}, false,
                                     false, false, 0, {}});

    const std::string inner = server.url("/wrapped.bin");
    // 真实快车格式：成对 [FLASHGET] 标记 + Base64
    const std::string wrapped = std::string("flashget://") +
                                base64_encode("[FLASHGET]" + inner +
                                              "[FLASHGET]");

    TempDir dir;
    DownloadOptions options;
    options.output_directory = dir.string();
    options.output_filename = "wrapped.bin";
    options.max_connections = 1;
    options.resume_enabled = false;

    // 共用任务入口：引擎构造即装载内建处理器（含 flashget 与 http），
    // 包装链接交给引擎路由——不预先手工插处理器
    falcon::DownloadEngine engine;
    engine.register_builtin_handlers(falcon::register_builtin_protocol_handlers);
    auto task = engine.add_task(wrapped, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));

    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));
    ASSERT_EQ(task->status(), falcon::TaskStatus::Completed);

    // 成品与源内容逐字节一致（若尾部 [FLASHGET] 未剥除，内层 URL 带
    // 标记尾巴将取不到资源，此处即失败）
    const std::string out_path = (dir.path() / "wrapped.bin").string();
    EXPECT_EQ(read_file(out_path), body);

    EXPECT_GE(server.count_requests("/wrapped.bin"), 1u);

    server.stop();
}

TEST_F(FlashGetPluginTest, FgShortFormDownloadsThroughSharedEntry) {
    using falcon::testscripts::FakeResponse;
    using falcon::testscripts::ScriptedHttpServer;
    using falcon::testscripts::TempDir;

    ScriptedHttpServer server;
    server.start();

    {
        ProtocolRegistry probe;
        falcon::register_builtin_protocol_handlers(probe);
        if (probe.get_handler_for_url(server.url("/short.bin")) == nullptr) {
            server.stop();
            GTEST_SKIP() << "HTTP plugin not compiled in; cannot exercise "
                            "fg:// delegation";
        }
    }

    const std::string body = "fg short-form payload\n";
    server.set_response("/short.bin",
                        FakeResponse{200, "OK", {}, body, false, {}, false,
                                     false, false, 0, {}});

    // fg:// 短格式：载荷就是原站 URL 本身
    const std::string wrapped = "fg://" + server.url("/short.bin");

    TempDir dir;
    DownloadOptions options;
    options.output_directory = dir.string();
    options.output_filename = "short.bin";
    options.max_connections = 1;
    options.resume_enabled = false;

    falcon::DownloadEngine engine;
    engine.register_builtin_handlers(falcon::register_builtin_protocol_handlers);
    auto task = engine.add_task(wrapped, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));

    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));
    ASSERT_EQ(task->status(), falcon::TaskStatus::Completed);
    EXPECT_EQ(read_file((dir.path() / "short.bin").string()), body);
    EXPECT_GE(server.count_requests("/short.bin"), 1u);

    server.stop();
}

TEST_F(FlashGetPluginTest, WrappedLinkPreservesPlusInQuery) {
    using falcon::testscripts::FakeResponse;
    using falcon::testscripts::ScriptedHttpServer;
    using falcon::testscripts::TempDir;

    ScriptedHttpServer server;
    server.start();

    {
        ProtocolRegistry probe;
        falcon::register_builtin_protocol_handlers(probe);
        if (probe.get_handler_for_url(server.url("/plus.bin")) == nullptr) {
            server.stop();
            GTEST_SKIP() << "HTTP plugin not compiled in; cannot exercise "
                            "query preservation";
        }
    }

    const std::string body = "plus query payload\n";
    server.set_response("/plus.bin",
                        FakeResponse{200, "OK", {}, body, false, {}, false,
                                     false, false, 0, {}});

    // 字面 + 不折成空格：若解码器沿用表单语义把 + 变空格，目标即失真
    // （载荷里的 %XX 序列合法解码不在本断言范围）
    const std::string query = "?sig=a+b+c";
    const std::string wrapped = std::string("flashget://") +
                                base64_encode("[FLASHGET]" +
                                              server.url("/plus.bin") + query +
                                              "[FLASHGET]");

    TempDir dir;
    DownloadOptions options;
    options.output_directory = dir.string();
    options.output_filename = "plus.bin";
    options.max_connections = 1;
    options.resume_enabled = false;

    falcon::DownloadEngine engine;
    engine.register_builtin_handlers(falcon::register_builtin_protocol_handlers);
    auto task = engine.add_task(wrapped, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));

    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));
    ASSERT_EQ(task->status(), falcon::TaskStatus::Completed);
    EXPECT_EQ(read_file((dir.path() / "plus.bin").string()), body);
    EXPECT_EQ(last_request_target(server, "/plus.bin"),
              "/plus.bin" + query);

    server.stop();
}

namespace {

class FGStubTarget final : public falcon::IProtocolHandler,
                           public ITransferSessionProvider {
public:
    std::string protocol_name() const override { return "stub-http"; }
    std::vector<std::string> supported_schemes() const override { return {"http"}; }
    bool can_handle(const std::string& url) const override {
        return url.rfind("http://", 0) == 0;
    }
    falcon::FileInfo get_file_info(const std::string& url,
                                   const DownloadOptions&) override {
        falcon::FileInfo i;
        i.url = url;
        return i;
    }
    void download(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {
        ++legacy_download_calls;
    }
    void pause(falcon::DownloadTask::Ptr) override {}
    void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
    void cancel(falcon::DownloadTask::Ptr) override {}

    std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& p) override {
        ++create_calls;
        last_url = p.url;
        return std::make_unique<Child>(p, *this);
    }

    struct Child final : TransferSession {
        Child(TransferSessionParameters p, FGStubTarget& o) : p_(std::move(p)), o_(o) {}
        const TransferSessionParameters& parameters() const noexcept override { return p_; }
        void run(TransferEventEmitter& events, TransferWriteBarrier&,
                 const std::function<bool()>&) override {
            ++o_.run_calls;
            if (o_.fail_in_child) {
                events.emit(TransferEventKind::Progress, 30, 100, 0);
                throw std::runtime_error("flashget child failure detail");
            }
            events.emit(TransferEventKind::Completed, 100, 100, 0);
        }
        TransferSessionParameters p_;
        FGStubTarget& o_;
    };

    int create_calls = 0;
    int run_calls = 0;
    int legacy_download_calls = 0;
    bool fail_in_child = false;
    std::string last_url;
};

}  // namespace

TEST(FlashGetNativeDelegationTest, TargetFailureKeepsReasonAndWrapperEmitsNoDuplicateFailed) {
    ProtocolRegistry registry;
    auto target = std::make_unique<FGStubTarget>();
    target->fail_in_child = true;
    auto* raw = target.get();
    registry.register_handler(std::move(target));

    falcon::protocols::FlashGetHandler fg;
    fg.set_protocol_registry(&registry);

    TransferSessionParameters params;
    params.task = falcon::TaskKey{"node-fg", 12};
    params.generation = 1;
    params.url = kFlashGetBase64Url;
    auto session = fg.create_session(params);
    ASSERT_NE(session, nullptr);

    std::vector<falcon::TransferEventKind> kinds;
    falcon::TransferEventGate gate(
        params.task, params.generation,
        [&kinds](const falcon::TransferEvent& e) {
            kinds.push_back(e.kind);
            return true;
        });
    TransferEventEmitter emitter(params.task, params.generation, gate);
    TransferWriteBarrier barrier;

    std::string caught;
    try {
        session->run(emitter, barrier, [] { return false; });
    } catch (const std::exception& e) {
        caught = e.what();
    }
    EXPECT_EQ(caught, "flashget child failure detail");
    ASSERT_EQ(kinds.size(), 1u);
    EXPECT_EQ(kinds[0], TransferEventKind::Progress);
    EXPECT_EQ(raw->create_calls, 1);
    EXPECT_EQ(raw->run_calls, 1);
    EXPECT_EQ(raw->legacy_download_calls, 0);
}

TEST(FlashGetNativeDelegationTest, InvalidPayloadRejectedBeforeTargetSession) {
    ProtocolRegistry registry;
    auto target = std::make_unique<FGStubTarget>();
    auto* raw = target.get();
    registry.register_handler(std::move(target));

    falcon::protocols::FlashGetHandler fg;
    fg.set_protocol_registry(&registry);
    TransferSessionParameters params;
    params.task = falcon::TaskKey{"node-bad", 1};
    params.generation = 1;
    params.url = "flashget://aGVsbG8=";  // base64("hello"): not an origin URL
    EXPECT_THROW(fg.create_session(params), std::exception);
    EXPECT_EQ(raw->create_calls, 0);
    EXPECT_EQ(raw->run_calls, 0);
}

TEST(FlashGetNativeDelegationTest, LegacyDownloadThrowsWithoutShadowOrDelegation) {
    ProtocolRegistry registry;
    auto target = std::make_unique<FGStubTarget>();
    auto* raw = target.get();
    registry.register_handler(std::move(target));

    falcon::protocols::FlashGetHandler fg;
    fg.set_protocol_registry(&registry);
    auto task = make_task(77, kFlashGetBase64Url);
    EXPECT_THROW(fg.download(task, nullptr), UnsupportedProtocolException);
    EXPECT_EQ(raw->create_calls, 0);
    EXPECT_EQ(raw->legacy_download_calls, 0);
}
