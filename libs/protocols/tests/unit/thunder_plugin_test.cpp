/**
 * @file thunder_plugin_test.cpp
 * @brief Thunder 协议插件测试
 *
 * 测试对象是 IProtocolHandler 公开接口面：协议名/协议簇/URL 识别/
 * get_file_info 解析（经典 AA..ZZ Base64 与 thunderxl 直链两种形态）/
 * 未知任务的 pause/cancel 安全空操作 / 注册表路由。
 * 解码函数是私有实现，只能经由 get_file_info 的抛错语义观测。
 * @date 2026-10-10
 */

#include <gtest/gtest.h>

#include "thunder_plugin.hpp"
#include "scripted_http_server.hpp"

#include <falcon/download_engine.hpp>
#include <falcon/download_task.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/protocol_registry.hpp>
#include <falcon/protocols/builtin_handlers.hpp>
#include <falcon/transfer_session.hpp>
#include <atomic>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using falcon::DownloadOptions;
using falcon::DownloadTask;
using falcon::InvalidURLException;
using falcon::ProtocolRegistry;
using falcon::UnsupportedProtocolException;
using falcon::TransferEventEmitter;
using falcon::TransferEventGate;
using falcon::TransferEventKind;
using falcon::TransferSession;
using falcon::TransferSessionParameters;
using falcon::TransferWriteBarrier;
using falcon::ITransferSessionProvider;
using falcon::protocols::ThunderHandler;

namespace {

// 经典迅雷链接：base64("AA" + "http://example.com/file.zip" + "ZZ")
constexpr const char* kClassicThunderUrl =
    "thunder://QUFodHRwOi8vZXhhbXBsZS5jb20vZmlsZS56aXBaWg==";
// thunderxl 直链：base64("http://example.com/file.zip")
constexpr const char* kXLThunderUrl =
    "thunderxl://aHR0cDovL2V4YW1wbGUuY29tL2ZpbGUuemlw";
// base64 解出 3 个 NUL 字节：非直链也非 AA..ZZ 形态
constexpr const char* kThunderNulPayload = "thunder://QUFB";

std::shared_ptr<DownloadTask> make_task(uint64_t id, const std::string& url) {
    return std::make_shared<DownloadTask>(id, url, DownloadOptions{});
}

// get_file_info 返回值带 [[nodiscard]]，EXPECT_THROW 直接收表达式会触发
// 弃用告警；经 lambda 转发让返回值保持"被使用"
template <typename F>
void expect_invalid_url(F&& call) {
    EXPECT_THROW(call(), InvalidURLException);
}

// 经典迅雷包装：base64("AA" + 原站 URL + "ZZ")。测试侧自持编码器，
// 不依赖 OpenSSL（编码面与插件解码面互为镜像，逐字节可验）。按 3 字节
// 分组直写，避开位缓冲实现里「尾部不足 3 字节」的移位陷阱。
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

}  // namespace

class ThunderPluginTest : public ::testing::Test {
protected:
    ThunderHandler handler_;
};

TEST_F(ThunderPluginTest, ProtocolName) {
    EXPECT_EQ(handler_.protocol_name(), "thunder");
}

TEST_F(ThunderPluginTest, MissingDecodedSessionTargetFailsWithoutLegacyFallback) {
    falcon::TransferSessionParameters parameters;
    parameters.task = {"thunder-test", 1};
    parameters.url = kXLThunderUrl;

    EXPECT_THROW(
        ([&] {
            auto session = handler_.create_session(parameters);
            (void)session;
        }()),
        UnsupportedProtocolException);
}

TEST_F(ThunderPluginTest, SupportedSchemes) {
    auto schemes = handler_.supported_schemes();
    EXPECT_NE(std::find(schemes.begin(), schemes.end(), std::string("thunder")),
              schemes.end());
    EXPECT_NE(std::find(schemes.begin(), schemes.end(), std::string("thunderxl")),
              schemes.end());
}

TEST_F(ThunderPluginTest, CanHandleMatrix) {
    EXPECT_TRUE(handler_.can_handle("thunder://QUFB"));
    EXPECT_TRUE(handler_.can_handle("thunderxl://QUFB"));
    EXPECT_FALSE(handler_.can_handle("http://example.com/file.zip"));
    EXPECT_FALSE(handler_.can_handle("flashget://QUFB"));
    EXPECT_FALSE(handler_.can_handle(""));
}

TEST_F(ThunderPluginTest, GetFileInfoClassicUrl) {
    auto info = handler_.get_file_info(kClassicThunderUrl, DownloadOptions{});
    EXPECT_EQ(info.url, kClassicThunderUrl);
    // 文件名与大小无法从迅雷链接直接获取，契约是占位值
    EXPECT_EQ(info.filename, "download");
    EXPECT_EQ(info.total_size, 0u);
    EXPECT_TRUE(info.supports_resume);
}

TEST_F(ThunderPluginTest, GetFileInfoXLUrl) {
    auto info = handler_.get_file_info(kXLThunderUrl, DownloadOptions{});
    EXPECT_EQ(info.url, kXLThunderUrl);
    EXPECT_EQ(info.filename, "download");
    EXPECT_EQ(info.total_size, 0u);
}

TEST_F(ThunderPluginTest, GetFileInfoRejectsMalformedUrls) {
    // 空载荷不匹配 ^(thunder|thunderxl)://(.+)$
    expect_invalid_url(
        [&] { return handler_.get_file_info("thunder://", DownloadOptions{}); });
    // 解码后既不是直链也没有 AA..ZZ 标记
    expect_invalid_url([&] {
        return handler_.get_file_info(kThunderNulPayload, DownloadOptions{});
    });
    // 非 thunder 前缀整体拒绝
    expect_invalid_url([&] {
        return handler_.get_file_info("http://example.com/file.zip",
                                       DownloadOptions{});
    });
}

TEST_F(ThunderPluginTest, RejectsRecursivePrivateLinkPayload) {
    const std::string nested =
        "thunder://" + base64_encode("AAhttp://example.com/file.zipZZ");
    expect_invalid_url([&] {
        return handler_.get_file_info(
            "thunder://" + base64_encode("AA" + nested + "ZZ"),
            DownloadOptions{});
    });
    EXPECT_THROW(
        [&] {
            return handler_.get_file_info(
                "thunderxl://" + base64_encode(nested), DownloadOptions{});
        }(),
        UnsupportedProtocolException);
}

// LINK-002：thunderxl:// 两种载荷语义——内嵌 http/https/ftp/magnet 直链
// 样例交给对应处理器跑完；复杂私有载荷回明确的「未支持」原因（不被
// 吞成 Invalid URL）
TEST_F(ThunderPluginTest, XLComplexPayloadReportsExplicitUnsupported) {
    // 路由：thunderxl 截给 thunder 处理器
    ProtocolRegistry registry;
    registry.register_handler(std::make_unique<ThunderHandler>());
    auto* routed = registry.get_handler_for_url("thunderxl://QUFB");
    ASSERT_NE(routed, nullptr);
    EXPECT_EQ(routed->protocol_name(), "thunder");

    // 复杂载荷（base64 解出非直链）：get_file_info 保型上抛
    std::string reason;
    try {
        handler_.get_file_info("thunderxl://QUFB", DownloadOptions{});
        FAIL() << "expected UnsupportedProtocolException";
    } catch (const UnsupportedProtocolException& e) {
        reason = e.what();
    }
    EXPECT_NE(reason.find("thunderxl"), std::string::npos)
        << "unsupported reason must name the protocol: " << reason;
    EXPECT_EQ(reason.find("Invalid thunder URL"), std::string::npos)
        << "unsupported payload must not read as a malformed link: " << reason;

    // DLC-104b：旧 download 入口已移除影子任务分支，调用显式失败且不进入执行态
    auto task = make_task(1, "thunderxl://QUFB");
    EXPECT_THROW(handler_.download(task, nullptr), UnsupportedProtocolException);
    EXPECT_NE(task->status(), falcon::TaskStatus::Downloading);
}

TEST_F(ThunderPluginTest, XLDirectLinkDownloadsThroughSharedEntry) {
    using falcon::testscripts::FakeResponse;
    using falcon::testscripts::ScriptedHttpServer;
    using falcon::testscripts::TempDir;

    ScriptedHttpServer server;
    server.start();

    {
        ProtocolRegistry probe;
        falcon::register_builtin_protocol_handlers(probe);
        if (probe.get_handler_for_url(server.url("/wrapped.bin")) == nullptr) {
            server.stop();
            GTEST_SKIP() << "HTTP plugin not compiled in; cannot exercise "
                            "wrapped-link delegation";
        }
    }

    const std::string body = "falcon thunderxl payload\n";
    server.set_response("/wrapped.bin",
                        FakeResponse{200, "OK", {}, body, false, {}, false,
                                     false, false, 0, {}});

    // thunderxl 内嵌直链（无 AA..ZZ 包装）：base64(inner)
    const std::string inner = server.url("/wrapped.bin");
    const std::string wrapped = "thunderxl://" + base64_encode(inner);

    TempDir dir;
    DownloadOptions options;
    options.output_directory = dir.string();
    options.output_filename = "wrapped.bin";
    options.max_connections = 1;
    options.resume_enabled = false;

    falcon::DownloadEngine engine;
    engine.register_builtin_handlers(falcon::register_builtin_protocol_handlers);
    auto task = engine.add_task(wrapped, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));

    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));
    ASSERT_EQ(task->status(), falcon::TaskStatus::Completed);

    const std::string out_path = (dir.path() / "wrapped.bin").string();
    EXPECT_EQ(read_file(out_path), body);
    EXPECT_GE(server.count_requests("/wrapped.bin"), 1u);

    server.stop();
}

TEST_F(ThunderPluginTest, XLEnvelopeDownloadsThroughSharedEntry) {
    using falcon::testscripts::FakeResponse;
    using falcon::testscripts::ScriptedHttpServer;
    using falcon::testscripts::TempDir;

    ScriptedHttpServer server;
    server.start();

    {
        ProtocolRegistry probe;
        falcon::register_builtin_protocol_handlers(probe);
        if (probe.get_handler_for_url(server.url("/envelope.bin")) == nullptr) {
            server.stop();
            GTEST_SKIP() << "HTTP plugin not compiled in; cannot exercise "
                            "envelope delegation";
        }
    }

    const std::string body = "falcon thunderxl envelope payload\n";
    server.set_response("/envelope.bin",
                        FakeResponse{200, "OK", {}, body, false, {}, false,
                                     false, false, 0, {}});

    // 经典 AA..ZZ 信封被 thunderxl 复用：base64("AA" + inner + "ZZ")
    const std::string inner = server.url("/envelope.bin");
    const std::string wrapped =
        "thunderxl://" + base64_encode("AA" + inner + "ZZ");

    TempDir dir;
    DownloadOptions options;
    options.output_directory = dir.string();
    options.output_filename = "envelope.bin";
    options.max_connections = 1;
    options.resume_enabled = false;

    falcon::DownloadEngine engine;
    engine.register_builtin_handlers(falcon::register_builtin_protocol_handlers);
    auto task = engine.add_task(wrapped, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));

    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));
    ASSERT_EQ(task->status(), falcon::TaskStatus::Completed);

    const std::string out_path = (dir.path() / "envelope.bin").string();
    EXPECT_EQ(read_file(out_path), body);
    EXPECT_GE(server.count_requests("/envelope.bin"), 1u);

    server.stop();
}

TEST_F(ThunderPluginTest, PauseAndCancelUnknownTaskAreSafeNoOps) {
    auto task = make_task(987654321u, kClassicThunderUrl);
    EXPECT_NO_THROW(handler_.pause(task));
    EXPECT_NO_THROW(handler_.resume(task, nullptr));
    EXPECT_NO_THROW(handler_.cancel(task));
}

TEST_F(ThunderPluginTest, SupportsResumeAndPriority) {
    EXPECT_TRUE(handler_.supports_resume());
    EXPECT_EQ(handler_.priority(), 40);
}

TEST_F(ThunderPluginTest, RegistryRoutesThunderUrlsToHandler) {
    ProtocolRegistry registry;
    registry.register_handler(std::make_unique<ThunderHandler>());
    EXPECT_EQ(registry.get_handler_for_url(kClassicThunderUrl)->protocol_name(),
              "thunder");
    EXPECT_EQ(registry.get_handler_for_url("http://example.com/file.zip"),
              nullptr);
}

//==============================================================================
// LINK-001：经典 thunder:// 包装链接经桌面/CLI/daemon 共用的任务入口
// （DownloadEngine + 内建注册表）在本地 HTTP 源下载成功，成品与源
// 内容逐字节一致。三入口均无 scheme 白名单、均把 URL 原样交给引擎，
// 故引擎级验收即覆盖三条路径；此处用内建注册表（register_builtin_
// protocol_handlers，引擎构造时自动装载）而非手工单插 thunder 处理器。
//==============================================================================

TEST_F(ThunderPluginTest, WrappedLinkDownloadsThroughSharedEntry) {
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

    const std::string body = "falcon wrapped-link payload\n";
    server.set_response("/wrapped.bin",
                        FakeResponse{200, "OK", {}, body, false, {}, false,
                                     false, false, 0, {}});

    const std::string inner = server.url("/wrapped.bin");
    const std::string wrapped =
        std::string("thunder://") + base64_encode("AA" + inner + "ZZ");

    TempDir dir;
    DownloadOptions options;
    options.output_directory = dir.string();
    options.output_filename = "wrapped.bin";
    options.max_connections = 1;
    options.resume_enabled = false;

    // 共用任务入口：引擎构造即装载内建处理器（含 thunder 与 http），
    // 包装链接交给引擎路由——不预先手工插处理器
    falcon::DownloadEngine engine;
    engine.register_builtin_handlers(falcon::register_builtin_protocol_handlers);
    auto task = engine.add_task(wrapped, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));

    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));
    ASSERT_EQ(task->status(), falcon::TaskStatus::Completed);

    // 成品与源内容逐字节一致
    const std::string out_path = (dir.path() / "wrapped.bin").string();
    EXPECT_EQ(read_file(out_path), body);

    // 服务器确已收到对内层 HTTP 源的请求——证明包装链接被真正解出并
    // 走到本地源，而非空完成
    EXPECT_GE(server.count_requests("/wrapped.bin"), 1u);

    server.stop();
}

// 经典包装 + 指定输出，交共用入口跑完一个任务（引擎由调用方持有，终态
// 在引擎析构前读出）
falcon::DownloadTask::Ptr run_wrapped(falcon::DownloadEngine& engine,
                                      const std::string& wrapped,
                                      const std::string& out_dir,
                                      const std::string& out_name) {
    DownloadOptions options;
    options.output_directory = out_dir;
    options.output_filename = out_name;
    options.max_connections = 1;
    options.resume_enabled = false;
    auto task = engine.add_task(wrapped, options);
    if (task == nullptr) {
        return nullptr;
    }
    if (!engine.start_task(task->id())) {
        return task;
    }
    task->wait_for(std::chrono::seconds(60));
    return task;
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

TEST_F(ThunderPluginTest, WrappedLinkPreservesSignedUrlAuthParams) {
    // LINK-003：签名 URL 的原始转义与 query 参数必须原样到达受保护源。
    // query 同时压进「会被重编码器弄坏」的字符：百分号编码序列（%2F/
    // %E4 中）、+、空格原样、& 与 = 的编码形态。受保护源按 path 记
    // 裁决表（授权/拒绝/过期），验证重心是签名 query 原样送达 + 三种
    // 裁决如实回传任务终态。
    using falcon::testscripts::FakeResponse;
    using falcon::testscripts::ScriptedHttpServer;
    using falcon::testscripts::TempDir;

    ScriptedHttpServer server;
    server.start();

    {
        ProtocolRegistry probe;
        falcon::register_builtin_protocol_handlers(probe);
        if (probe.get_handler_for_url(server.url("/ok.bin")) == nullptr) {
            server.stop();
            GTEST_SKIP() << "HTTP plugin not compiled in; cannot exercise "
                            "signed-URL delegation";
        }
    }

    const std::string auth_query =
        "?sig=%2Fenc%2Bed%20abc&t=1733200000&user=%E4%B8%AD&k=a%26b";
    const std::string body = "protected payload\n";
    server.set_response("/ok.bin",
                        FakeResponse{200, "OK", {}, body, false, {}, false,
                                     false, false, 0, {}});
    server.set_response("/denied.bin",
                        FakeResponse{403, "Forbidden", {}, "{}", false, {},
                                     false, false, false, 0, {}});
    server.set_response("/expired.bin",
                        FakeResponse{410, "Gone", {}, "{}", false, {}, false,
                                     false, false, 0, {}});

    auto wrapped_of = [&](const std::string& path) {
        const std::string inner = server.url(path) + auth_query;
        return std::string("thunder://") + base64_encode("AA" + inner + "ZZ");
    };

    TempDir dir;

    // 授权成功：200 + 成品逐字节一致 + 服务器看到的请求目标原样
    falcon::DownloadEngine engine_ok;
    engine_ok.register_builtin_handlers(falcon::register_builtin_protocol_handlers);
    auto ok = run_wrapped(engine_ok, wrapped_of("/ok.bin"), dir.string(),
                          "ok.bin");
    ASSERT_NE(ok, nullptr);
    EXPECT_EQ(ok->status(), falcon::TaskStatus::Completed);
    EXPECT_EQ(read_file((dir.path() / "ok.bin").string()), body);
    EXPECT_EQ(last_request_target(server, "/ok.bin"),
              "/ok.bin" + auth_query);

    // 拒绝：403 如实映射任务失败，签名 query 原样送达（错的也要按
    // 原样送出去，源才有资格判「拒绝」）
    falcon::DownloadEngine engine_denied;
    engine_denied.register_builtin_handlers(falcon::register_builtin_protocol_handlers);
    auto denied =
        run_wrapped(engine_denied, wrapped_of("/denied.bin"), dir.string(),
                    "denied.bin");
    ASSERT_NE(denied, nullptr);
    EXPECT_EQ(denied->status(), falcon::TaskStatus::Failed);
    EXPECT_EQ(last_request_target(server, "/denied.bin"),
              "/denied.bin" + auth_query);

    // 过期：410 同样如实映射失败
    falcon::DownloadEngine engine_expired;
    engine_expired.register_builtin_handlers(falcon::register_builtin_protocol_handlers);
    auto expired =
        run_wrapped(engine_expired, wrapped_of("/expired.bin"), dir.string(),
                    "expired.bin");
    ASSERT_NE(expired, nullptr);
    EXPECT_EQ(expired->status(), falcon::TaskStatus::Failed);
    EXPECT_EQ(last_request_target(server, "/expired.bin"),
              "/expired.bin" + auth_query);

    server.stop();
}

TEST_F(ThunderPluginTest, SharedEntryRoutesWrappedSchemeWithoutAllowlist) {
    // 编码器自检：与既有经典向量逐字节一致（防自持编码器尾部移位错）
    EXPECT_EQ(base64_encode("AAhttp://example.com/file.zipZZ"),
              "QUFodHRwOi8vZXhhbXBsZS5jb20vZmlsZS56aXBaWg==");

    // 共用入口按 scheme 路由：thunder:// 截给 thunder，http:// 照常
    // 给 http——不存在 scheme 白名单拒绝包装链接（daemon RPC 与
    // CLI 把 URL 原样交给引擎，故这一条即三入口的共用事实）
    ProtocolRegistry registry;
    falcon::register_builtin_protocol_handlers(registry);

    auto* routed = registry.get_handler_for_url(
        std::string("thunder://") + base64_encode("AAhttp://x/z.zipZZ"));
    ASSERT_NE(routed, nullptr);
    EXPECT_EQ(routed->protocol_name(), "thunder");

    auto* plain = registry.get_handler_for_url("http://example.com/z.zip");
    if (plain != nullptr) {
        EXPECT_EQ(plain->protocol_name(), "http");
    }
}

namespace {

/// DLC-104b：原生目标会话桩，记录子会话收到的参数与取消观察。
class StubNativeTarget final : public falcon::IProtocolHandler,
                               public ITransferSessionProvider {
public:
    enum class Mode { EmitCompleted, WaitForCancel };

    explicit StubNativeTarget(Mode mode = Mode::EmitCompleted) : mode_(mode) {}

    std::string protocol_name() const override { return "stub-http"; }
    std::vector<std::string> supported_schemes() const override { return {"http"}; }
    bool can_handle(const std::string& url) const override {
        return url.rfind("http://", 0) == 0;
    }
    falcon::FileInfo get_file_info(const std::string& url,
                                   const DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        return info;
    }
    void download(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {
        ++legacy_download_calls;
    }
    void pause(falcon::DownloadTask::Ptr) override { ++legacy_pause_calls; }
    void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
    void cancel(falcon::DownloadTask::Ptr) override { ++legacy_cancel_calls; }

    std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override {
        ++create_session_calls;
        last_parameters = parameters;
        return std::make_unique<ChildSession>(parameters, *this);
    }

    struct ChildSession final : TransferSession {
        ChildSession(TransferSessionParameters p, StubNativeTarget& owner)
            : params(std::move(p)), owner(owner) {}
        const TransferSessionParameters& parameters() const noexcept override {
            return params;
        }
        void run(TransferEventEmitter& events, TransferWriteBarrier&,
                 const std::function<bool()>& cancelled) override {
            if (owner.mode_ == Mode::EmitCompleted) {
                if (cancelled && cancelled()) owner.child_saw_cancelled.store(true);
                events.emit(TransferEventKind::Completed, 100, 100, 0);
                return;
            }
            for (int i = 0; i < 2000; ++i) {
                if (cancelled && cancelled()) {
                    owner.child_saw_cancelled.store(true);
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
        TransferSessionParameters params;
        StubNativeTarget& owner;
    };

    int create_session_calls = 0;
    int legacy_download_calls = 0;
    int legacy_pause_calls = 0;
    int legacy_cancel_calls = 0;
    std::atomic<bool> child_saw_cancelled{false};
    TransferSessionParameters last_parameters;

private:
    Mode mode_;
};

}  // namespace

TEST(ThunderNativeDelegationTest, DecodedTargetRunsInChildSessionWithoutShadowTask) {
    ProtocolRegistry registry;
    auto target = std::make_unique<StubNativeTarget>();
    auto* target_raw = target.get();
    registry.register_handler(std::move(target));

    ThunderHandler thunder;
    thunder.set_protocol_registry(&registry);

    TransferSessionParameters params;
    params.task = falcon::TaskKey{"node-1", 77};
    params.generation = 3;
    params.url = kClassicThunderUrl;
    params.output_path = "/tmp/dlc104b-thunder.bin";
    params.flow_budget = std::make_shared<falcon::DataFlowBudget>(8, 4, 4);

    auto session = thunder.create_session(params);
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(session->parameters().url, params.url);
    EXPECT_EQ(target_raw->create_session_calls, 1);
    EXPECT_EQ(target_raw->last_parameters.url, "http://example.com/file.zip");
    EXPECT_EQ(target_raw->last_parameters.task, params.task);
    EXPECT_EQ(target_raw->last_parameters.generation, params.generation);
    EXPECT_EQ(target_raw->last_parameters.output_path, params.output_path);
    EXPECT_EQ(target_raw->last_parameters.flow_budget, params.flow_budget);

    falcon::TransferEventGate gate(
        params.task, params.generation,
        [](const falcon::TransferEvent&) { return true; });
    TransferEventEmitter emitter(params.task, params.generation, gate);
    TransferWriteBarrier barrier;
    session->run(emitter, barrier, [] { return false; });

    EXPECT_EQ(target_raw->legacy_download_calls, 0);
    EXPECT_EQ(target_raw->legacy_pause_calls, 0);
    EXPECT_EQ(target_raw->legacy_cancel_calls, 0);
}

TEST(ThunderNativeDelegationTest, CancellationPredicateReachesTargetSession) {
    ProtocolRegistry registry;
    auto target = std::make_unique<StubNativeTarget>(
        StubNativeTarget::Mode::WaitForCancel);
    auto* target_raw = target.get();
    registry.register_handler(std::move(target));

    ThunderHandler thunder;
    thunder.set_protocol_registry(&registry);

    TransferSessionParameters params;
    params.task = falcon::TaskKey{"node-cancel", 5};
    params.generation = 1;
    params.url = kClassicThunderUrl;
    auto session = thunder.create_session(params);
    ASSERT_NE(session, nullptr);

    falcon::TransferEventGate gate(
        params.task, params.generation,
        [](const falcon::TransferEvent&) { return true; });
    TransferEventEmitter emitter(params.task, params.generation, gate);
    TransferWriteBarrier barrier;
    std::atomic<bool> cancelled{false};
    std::thread runner([&] {
        session->run(emitter, barrier, [&] { return cancelled.load(); });
    });
    // 等待子会话已进入 run（create_session 同步完成，进入轮询仅需极短调度）
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    cancelled.store(true);
    runner.join();
    EXPECT_TRUE(target_raw->child_saw_cancelled.load());
}

TEST(ThunderNativeDelegationTest, LegacyDownloadThrowsWithoutDelegatingOrShadow) {
    ProtocolRegistry registry;
    auto target = std::make_unique<StubNativeTarget>();
    auto* raw = target.get();
    registry.register_handler(std::move(target));

    ThunderHandler thunder;
    thunder.set_protocol_registry(&registry);
    auto task = make_task(42, kClassicThunderUrl);
    EXPECT_THROW(thunder.download(task, nullptr), UnsupportedProtocolException);
    EXPECT_EQ(raw->create_session_calls, 0);
    EXPECT_EQ(raw->legacy_download_calls, 0);
    EXPECT_NE(task->status(), falcon::TaskStatus::Downloading);
}
