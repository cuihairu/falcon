/**
 * @file qqdl_plugin_test.cpp
 * @brief QQ 旋风 (QQDL) 协议插件测试
 *
 * 测试对象是 IProtocolHandler 公开接口面：协议名/协议簇/URL 识别/
 * get_file_info 解析（GID 竖线分隔与 Base64 直链两种形态，GID-only
 * 显式报服务不可用）/ 未知任务的 pause/cancel 安全空操作 / 注册表路由 /
 * 包装链接经共用任务入口（DownloadEngine + 内建注册表）落到本地源的
 * 端到端下载。解码函数是私有实现，只能经由 get_file_info 的抛错语义观测。
 * @date 2026-10-10
 */

#include <gtest/gtest.h>

#include <functional>
#include <vector>

#include "qqdl_plugin.hpp"
#include "scripted_http_server.hpp"

#include <falcon/download_engine.hpp>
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
using falcon::UnsupportedProtocolException;
using falcon::protocols::QQDLHandler;
using falcon::TransferEventEmitter;
using falcon::TransferEventGate;
using falcon::TransferEventKind;
using falcon::TransferSession;
using falcon::TransferSessionParameters;
using falcon::TransferWriteBarrier;
using falcon::ITransferSessionProvider;

namespace {

// qqdl Base64 直链：base64("http://example.com/file.zip")
constexpr const char* kQQDLBase64Url =
    "qqdl://aHR0cDovL2V4YW1wbGUuY29tL2ZpbGUuemlw";
// base64("hello")：解码成功但提取不出 URL
constexpr const char* kQQDLNonUrlPayload = "qqlink://aGVsbG8=";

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

}  // namespace

class QQDLPluginTest : public ::testing::Test {
protected:
    QQDLHandler handler_;
};

TEST_F(QQDLPluginTest, ProtocolName) {
    EXPECT_EQ(handler_.protocol_name(), "qqdl");
}

TEST_F(QQDLPluginTest, SupportedSchemes) {
    auto schemes = handler_.supported_schemes();
    EXPECT_NE(std::find(schemes.begin(), schemes.end(), std::string("qqlink")),
              schemes.end());
    EXPECT_NE(std::find(schemes.begin(), schemes.end(), std::string("qqdl")),
              schemes.end());
}

TEST_F(QQDLPluginTest, CanHandleMatrix) {
    EXPECT_TRUE(handler_.can_handle("qqlink://QUFB"));
    EXPECT_TRUE(handler_.can_handle("qqdl://QUFB"));
    EXPECT_FALSE(handler_.can_handle("http://example.com/file.zip"));
    EXPECT_FALSE(handler_.can_handle("thunder://QUFB"));
    EXPECT_FALSE(handler_.can_handle(""));
}

TEST_F(QQDLPluginTest, GetFileInfoGidForm) {
    // GID 形态：第一段是 GID，第二段取到下一个竖线为 URL
    const std::string url = "qqlink://gid123|http://example.com/file.zip|extra";
    auto info = handler_.get_file_info(url, DownloadOptions{});
    EXPECT_EQ(info.url, url);
    EXPECT_EQ(info.filename, "download");
    EXPECT_EQ(info.total_size, 0u);
    EXPECT_TRUE(info.supports_resume);
}

TEST_F(QQDLPluginTest, GetFileInfoBase64Form) {
    auto info = handler_.get_file_info(kQQDLBase64Url, DownloadOptions{});
    EXPECT_EQ(info.url, kQQDLBase64Url);
    EXPECT_EQ(info.filename, "download");
    EXPECT_EQ(info.total_size, 0u);
}

TEST_F(QQDLPluginTest, GetFileInfoRejectsMalformedUrls) {
    // 空载荷不匹配 ^(qqlink|qqdl)://(.+)$
    expect_invalid_url(
        [&] { return handler_.get_file_info("qqlink://", DownloadOptions{}); });
    // Base64 解码失败的垃圾载荷
    expect_invalid_url(
        [&] { return handler_.get_file_info("qqdl://!!!", DownloadOptions{}); });
    // 解码成功但提取不出含 "://" 的 URL
    expect_invalid_url([&] {
        return handler_.get_file_info(kQQDLNonUrlPayload, DownloadOptions{});
    });
    // 非 qqdl 前缀整体拒绝
    expect_invalid_url([&] {
        return handler_.get_file_info("http://example.com/file.zip",
                                       DownloadOptions{});
    });
}

TEST_F(QQDLPluginTest, RejectsRecursivePrivateLinkPayload) {
    const std::string nested =
        "qqdl://" + base64_encode("http://example.com/file.zip");
    expect_invalid_url([&] {
        return handler_.get_file_info(
            "qqdl://" + base64_encode(nested), DownloadOptions{});
    });
}

TEST_F(QQDLPluginTest, PauseAndCancelUnknownTaskAreSafeNoOps) {
    auto task = make_task(987654321u, kQQDLBase64Url);
    EXPECT_NO_THROW(handler_.pause(task));
    EXPECT_NO_THROW(handler_.resume(task, nullptr));
    EXPECT_NO_THROW(handler_.cancel(task));
}

TEST_F(QQDLPluginTest, SupportsResumeAndPriority) {
    EXPECT_TRUE(handler_.supports_resume());
    EXPECT_EQ(handler_.priority(), 35);
}

TEST_F(QQDLPluginTest, RegistryRoutesQQDLUrlsToHandler) {
    ProtocolRegistry registry;
    registry.register_handler(std::make_unique<QQDLHandler>());
    EXPECT_EQ(
        registry.get_handler_for_url(kQQDLBase64Url)->protocol_name(), "qqdl");
    EXPECT_EQ(registry.get_handler_for_url("http://example.com/file.zip"),
              nullptr);
}

//==============================================================================
// LINK-005：GID 形态的验收分界——含显式原站 URL 的样例可解析（既有
// GetFileInfoGidForm 已覆盖），只剩离线 GID 的样例必须显式报服务不可用；
// 以及真实生成器的内层 QQDL:// 前缀剥除。
//==============================================================================

TEST_F(QQDLPluginTest, GidOnlyLinkReportsServiceUnavailable) {
    // 只有 GID/元数据字段、没有原站 URL：离线解析服务已停运，必须显式
    // 报不可用，而不是静默解出垃圾
    const std::string gid_only = "qqlink://gid123|movie.rar|1048576|0";
    try {
        (void)handler_.get_file_info(gid_only, DownloadOptions{});
        FAIL() << "expected UnsupportedProtocolException";
    } catch (const UnsupportedProtocolException& e) {
        EXPECT_NE(std::string(e.what()).find("unavailable"),
                  std::string::npos)
            << "message should state the service is unavailable: " << e.what();
    }

    // 下载路径同样拒绝，错误信息落到任务上
    auto task = make_task(4242u, gid_only);
    EXPECT_THROW(handler_.download(task, nullptr), std::exception);
    EXPECT_NE(task->error_message().find("unavailable"), std::string::npos)
        << "task error should state the service is unavailable: "
        << task->error_message();
}

TEST_F(QQDLPluginTest, Base64FormAcceptsInnerQqdlPrefix) {
    // 真实生成器存在内层再包一层 QQDL:// 的变体（大小写不敏感），剥除
    // 后照常提取原站 URL
    auto info = handler_.get_file_info(
        std::string("qqdl://") +
            base64_encode("QQDL://http://example.com/file.zip"),
        DownloadOptions{});
    EXPECT_EQ(info.filename, "download");
    EXPECT_TRUE(info.supports_resume);
}

//==============================================================================
// LINK-005：Base64 包装链接经桌面/CLI/daemon 共用的任务入口
// （DownloadEngine + 内建注册表）在本地 HTTP 源下载成功，成品与源
// 内容逐字节一致。三入口均无 scheme 白名单、均把 URL 原样交给引擎，
// 故引擎级验收即覆盖三条路径。
//==============================================================================

TEST_F(QQDLPluginTest, WrappedLinkDownloadsThroughSharedEntry) {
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

    const std::string body = "qqdl wrapped-link payload\n";
    server.set_response("/wrapped.bin",
                        FakeResponse{200, "OK", {}, body, false, {}, false,
                                     false, false, 0, {}});

    const std::string inner = server.url("/wrapped.bin");
    const std::string wrapped =
        std::string("qqdl://") + base64_encode(inner);

    TempDir dir;
    DownloadOptions options;
    options.output_directory = dir.string();
    options.output_filename = "wrapped.bin";
    options.max_connections = 1;
    options.resume_enabled = false;

    // 共用任务入口：引擎构造即装载内建处理器（含 qqdl 与 http），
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

namespace {

class QQDLStubTarget final : public falcon::IProtocolHandler,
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
        last_task = p.task;
        last_generation = p.generation;
        return std::make_unique<Child>(p, *this);
    }

    struct Child final : TransferSession {
        Child(TransferSessionParameters p, QQDLStubTarget& o) : p_(std::move(p)), o_(o) {}
        const TransferSessionParameters& parameters() const noexcept override { return p_; }
        void run(TransferEventEmitter& events, TransferWriteBarrier&,
                 const std::function<bool()>&) override {
            ++o_.run_calls;
            events.emit(TransferEventKind::Completed, 10, 10, 0);
        }
        TransferSessionParameters p_;
        QQDLStubTarget& o_;
    };

    int create_calls = 0;
    int run_calls = 0;
    int legacy_download_calls = 0;
    std::string last_url;
    falcon::TaskKey last_task;
    int last_generation = 0;
};

}  // namespace

TEST(QQDLNativeDelegationTest, ValidLinkCreatesTargetSessionOnceAndRunsOnce) {
    ProtocolRegistry registry;
    auto target = std::make_unique<QQDLStubTarget>();
    auto* raw = target.get();
    registry.register_handler(std::move(target));

    QQDLHandler qqdl;
    qqdl.set_protocol_registry(&registry);

    TransferSessionParameters params;
    params.task = falcon::TaskKey{"node-q", 9};
    params.generation = 2;
    params.url = kQQDLBase64Url;

    auto session = qqdl.create_session(params);
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(raw->create_calls, 1);
    EXPECT_EQ(raw->last_url, "http://example.com/file.zip");
    EXPECT_EQ(raw->last_task, params.task);
    EXPECT_EQ(raw->last_generation, params.generation);
    EXPECT_EQ(session->parameters().url, params.url);

    falcon::TransferEventGate gate(
        params.task, params.generation,
        [](const falcon::TransferEvent&) { return true; });
    TransferEventEmitter emitter(params.task, params.generation, gate);
    TransferWriteBarrier barrier;
    session->run(emitter, barrier, [] { return false; });

    EXPECT_EQ(raw->create_calls, 1);
    EXPECT_EQ(raw->run_calls, 1);
    EXPECT_EQ(raw->legacy_download_calls, 0);
}

TEST(QQDLNativeDelegationTest, InvalidLinkCreatesNoTargetSessionAndNoRequest) {
    ProtocolRegistry registry;
    auto target = std::make_unique<QQDLStubTarget>();
    auto* raw = target.get();
    registry.register_handler(std::move(target));

    QQDLHandler qqdl;
    qqdl.set_protocol_registry(&registry);

    TransferSessionParameters params;
    params.task = falcon::TaskKey{"node-bad", 1};
    params.generation = 1;
    params.url = kQQDLNonUrlPayload;
    EXPECT_THROW(qqdl.create_session(params), std::exception);

    params.url = "qqlink://gid123|movie.rar|1048576|0";
    EXPECT_THROW(qqdl.create_session(params), std::exception);

    EXPECT_EQ(raw->create_calls, 0);
    EXPECT_EQ(raw->run_calls, 0);
    EXPECT_EQ(raw->legacy_download_calls, 0);
}

TEST(QQDLNativeDelegationTest, LegacyDownloadNeverDelegatesOrCreatesShadow) {
    ProtocolRegistry registry;
    auto target = std::make_unique<QQDLStubTarget>();
    auto* raw = target.get();
    registry.register_handler(std::move(target));

    QQDLHandler qqdl;
    qqdl.set_protocol_registry(&registry);
    auto task = make_task(55, kQQDLBase64Url);
    EXPECT_THROW(qqdl.download(task, nullptr), UnsupportedProtocolException);
    EXPECT_EQ(raw->create_calls, 0);
    EXPECT_EQ(raw->legacy_download_calls, 0);
}
