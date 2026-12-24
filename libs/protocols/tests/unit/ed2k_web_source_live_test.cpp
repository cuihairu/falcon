//! ED2K-006 真机走查（环境门控，CI 无真实 HTTP 源时跳过）：
//! ed2k 链接 |s=http://…| 网页源经注册表委托到真 HTTP 处理器
//!（libcurl 数据面），下载后按「字节数 + 文件 MD4」校验，与链接
//! 携带的种子文件逐字节比对。
//!
//! 打开方式（本机起 python3 -m http.server 供载荷）：
//!   FALCON_ED2K_LIVE_WEB_URL=http://127.0.0.1:8000/falcon-payload-512k.bin
//!   FALCON_ED2K_LIVE_WEB_SIZE=524288
//!   FALCON_ED2K_LIVE_WEB_MD4=449263cdc53653ba440f09fc274e9827
//!   FALCON_ED2K_LIVE_WEB_SRC=<种子文件路径>（可选，提供则逐字节比对）

#include <gtest/gtest.h>

#include "ed2k_plugin.hpp"
#include "http_handler.hpp"
#include "md4.hpp"
#include "scripted_http_server.hpp"

#include <falcon/download_engine.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/transfer_session.hpp>
#include <falcon/download_task.hpp>
#include <falcon/protocol_registry.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace {

using falcon::DownloadOptions;
using falcon::DownloadTask;
using falcon::ProtocolRegistry;
using falcon::TaskStatus;
using falcon::protocols::create_http_handler;
using falcon::protocols::ED2KHandler;

std::string md4_hex(const std::vector<uint8_t>& bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    const auto hash = falcon::protocols::ed2k::md4(bytes);
    std::string result;
    result.reserve(hash.size() * 2);
    for (const auto byte : hash) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 0x0f]);
    }
    return result;
}

std::vector<uint8_t> test_payload() {
    std::vector<uint8_t> bytes(128 * 1024);
    for (size_t i = 0; i < bytes.size(); ++i) {
        bytes[i] = static_cast<uint8_t>((i * 29 + (i >> 7)) & 0xff);
    }
    return bytes;
}

void register_http_and_ed2k(falcon::DownloadEngine& engine) {
    engine.register_handler(create_http_handler());
    engine.register_handler(std::make_unique<ED2KHandler>());
}

falcon::DownloadOptions web_task_options(const std::string& name) {
    falcon::DownloadOptions options;
    options.output_directory = std::filesystem::temp_directory_path().string();
    options.output_filename = name;
    return options;
}

TEST(Ed2kWebSourceTransferSessionTest, WebSourceThroughRealHttpHandler)
{
    const char* url = std::getenv("FALCON_ED2K_LIVE_WEB_URL");
    const char* size = std::getenv("FALCON_ED2K_LIVE_WEB_SIZE");
    const char* md4hex = std::getenv("FALCON_ED2K_LIVE_WEB_MD4");
    if (url == nullptr || size == nullptr || md4hex == nullptr) {
        GTEST_SKIP() << "live web source env not set";
    }

    const std::string link = "ed2k://|file|web-live.bin|" + std::string(size) +
                             "|" + std::string(md4hex) + "|s=" + url + "|/";
    falcon::DownloadEngine engine;
    register_http_and_ed2k(engine);
    const std::string out = (std::filesystem::temp_directory_path() /
                             "falcon-ed2k-web-live.out").string();
    std::remove(out.c_str());
    auto options = web_task_options("falcon-ed2k-web-live.out");
    options.output_filename = "falcon-ed2k-web-live.out";
    auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    task->set_output_path(out);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();

    const char* src_path = std::getenv("FALCON_ED2K_LIVE_WEB_SRC");
    if (src_path != nullptr) {
        std::ifstream src(src_path, std::ios::binary);
        std::ifstream got(out, std::ios::binary);
        ASSERT_TRUE(src) << "missing live source file";
        ASSERT_TRUE(got) << "missing downloaded output";
        std::vector<char> want{std::istreambuf_iterator<char>(src),
                               std::istreambuf_iterator<char>()};
        std::vector<char> have{std::istreambuf_iterator<char>(got),
                               std::istreambuf_iterator<char>()};
        ASSERT_EQ(want.size(), have.size()) << "size diverged";
        EXPECT_EQ(0, std::memcmp(want.data(), have.data(), want.size()));
    }
    std::remove(out.c_str());
}

TEST(Ed2kWebSourceTransferSessionTest, TaskManagerHttpSessionVerifiesAndPublishes)
{
    const auto payload = test_payload();
    falcon::testscripts::ScriptedHttpServer server;
    server.start();
    falcon::testscripts::FakeResponse response;
    response.body.assign(reinterpret_cast<const char*>(payload.data()),
                         payload.size());
    response.headers.emplace_back("Content-Length",
                                  std::to_string(payload.size()));
    server.set_response("/payload.bin", response);

    falcon::DownloadEngine engine;
    register_http_and_ed2k(engine);
    const auto options = web_task_options("falcon-ed2k-web-session-ok.bin");
    const auto output = (std::filesystem::temp_directory_path() /
                         options.output_filename).string();
    std::error_code ec;
    std::filesystem::remove(output, ec);
    const auto url = server.url("/payload.bin");
    const auto link = "ed2k://|file|payload.bin|" +
                      std::to_string(payload.size()) + "|" + md4_hex(payload) +
                      "|s=" + url + "|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(30)));
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();

    std::ifstream file(output, std::ios::binary);
    std::vector<uint8_t> actual((std::istreambuf_iterator<char>(file)), {});
    EXPECT_EQ(payload, actual);
    EXPECT_EQ(1u, server.count_requests("/payload.bin", "GET"));
    std::filesystem::remove(output, ec);
}

TEST(Ed2kWebSourceTransferSessionTest, Md4MismatchDoesNotPublishOutput)
{
    const auto expected = test_payload();
    auto corrupted = expected;
    corrupted.back() ^= 0xff;
    falcon::testscripts::ScriptedHttpServer server;
    server.start();
    falcon::testscripts::FakeResponse response;
    response.body.assign(reinterpret_cast<const char*>(corrupted.data()),
                         corrupted.size());
    response.headers.emplace_back("Content-Length",
                                  std::to_string(corrupted.size()));
    server.set_response("/payload.bin", response);

    falcon::DownloadEngine engine;
    register_http_and_ed2k(engine);
    const auto options = web_task_options("falcon-ed2k-web-session-bad.bin");
    const auto output = (std::filesystem::temp_directory_path() /
                         options.output_filename).string();
    std::error_code ec;
    std::filesystem::remove(output, ec);
    const auto url = server.url("/payload.bin");
    const auto link = "ed2k://|file|payload.bin|" +
                      std::to_string(expected.size()) + "|" + md4_hex(expected) +
                      "|s=" + url + "|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(30)));
    EXPECT_EQ(TaskStatus::Failed, task->status());
    EXPECT_NE(std::string::npos, task->error_message().find("MD4 mismatch"));
    EXPECT_FALSE(std::filesystem::exists(output));
    EXPECT_FALSE(std::filesystem::exists(output + ".falcon.web.tmp"));
    EXPECT_FALSE(std::filesystem::exists(output +
                                        ".falcon.web.tmp.falcon.tmp"));
    std::filesystem::remove(output + ".falcon.web.tmp", ec);
}

TEST(Ed2kWebSourceTransferSessionTest, MissingHttpProviderFailsWithoutOutput)
{
    const auto payload = test_payload();
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    const auto options = web_task_options("falcon-ed2k-web-session-no-http.bin");
    const auto output = (std::filesystem::temp_directory_path() /
                         options.output_filename).string();
    std::error_code ec;
    std::filesystem::remove(output, ec);
    const auto link = "ed2k://|file|payload.bin|" +
                      std::to_string(payload.size()) + "|" + md4_hex(payload) +
                      "|s=http://127.0.0.1:1/payload.bin|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(10)));
    EXPECT_EQ(TaskStatus::Failed, task->status());
    EXPECT_NE(std::string::npos,
              task->error_message().find("no TransferSession provider"));
    EXPECT_FALSE(std::filesystem::exists(output));
}


namespace {

/// Wraps real HTTP handler: counts legacy virtual download calls and child session creations,
/// Verify ED2K web sources run only via child sessions with zero legacy entries and zero shadow tasks.
class CountingHttpProvider final : public falcon::IProtocolHandler,
                                   public falcon::ITransferSessionProvider {
public:
    CountingHttpProvider()
        : inner_(create_http_handler()),
          inner_provider_(dynamic_cast<falcon::ITransferSessionProvider*>(inner_.get())) {}

    std::string protocol_name() const override { return inner_->protocol_name(); }
    std::vector<std::string> supported_schemes() const override { return inner_->supported_schemes(); }
    bool can_handle(const std::string& url) const override { return inner_->can_handle(url); }
    falcon::FileInfo get_file_info(const std::string& url, const DownloadOptions& o) override {
        return inner_->get_file_info(url, o);
    }
    void download(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {
        ++legacy_download_calls;
    }
    void pause(falcon::DownloadTask::Ptr t) override { inner_->pause(t); }
    void resume(falcon::DownloadTask::Ptr t, falcon::IEventListener* l) override { inner_->resume(t, l); }
    void cancel(falcon::DownloadTask::Ptr t) override { inner_->cancel(t); }

    std::unique_ptr<falcon::TransferSession> create_session(
        const falcon::TransferSessionParameters& p) override {
        ++session_creations;
        last_session_url = p.url;
        return inner_provider_->create_session(p);
    }

    std::unique_ptr<falcon::IProtocolHandler> inner_;
    falcon::ITransferSessionProvider* inner_provider_ = nullptr;
    std::atomic<int> legacy_download_calls{0};
    std::atomic<int> session_creations{0};
    std::string last_session_url;
};

}  // namespace

TEST(Ed2kWebSourceContract104eTest, WebSourceRunsInChildSessionWithoutLegacyDownload) {
    const auto payload = test_payload();
    falcon::testscripts::ScriptedHttpServer server;
    server.start();
    falcon::testscripts::FakeResponse response;
    response.body.assign(reinterpret_cast<const char*>(payload.data()), payload.size());
    response.headers.emplace_back("Content-Length", std::to_string(payload.size()));
    server.set_response("/src.bin", response);

    ProtocolRegistry registry;
    auto provider = std::make_unique<CountingHttpProvider>();
    auto* raw_provider = provider.get();
    registry.register_handler(std::move(provider));
    auto ed2k = std::make_unique<ED2KHandler>();
    ed2k->set_protocol_registry(&registry);
    registry.register_handler(std::move(ed2k));

    const std::string out = (std::filesystem::temp_directory_path() /
                             "falcon-ed2k-web-104e-ok.bin").string();
    std::error_code ec;
    std::filesystem::remove(out, ec);

    falcon::TransferSessionParameters params;
    params.task = falcon::TaskKey{"node-ed2k-104e", 1};
    params.generation = 1;
    params.url = "ed2k://|file|payload.bin|" + std::to_string(payload.size()) +
                 "|" + md4_hex(payload) + "|s=" + server.url("/src.bin") + "|/";
    params.output_path = out;
    params.options.max_connections = 1;
    params.options.resume_enabled = false;

    ED2KHandler direct;
    direct.set_protocol_registry(&registry);
    auto session = direct.create_session(params);
    ASSERT_NE(session, nullptr);
    int completed_count = 0;
    falcon::TransferEventGate gate(
        params.task, params.generation,
        [&](const falcon::TransferEvent& e) {
            if (e.kind == falcon::TransferEventKind::Completed) ++completed_count;
            return true;
        });
    falcon::TransferEventEmitter emitter(params.task, params.generation, gate);
    falcon::TransferWriteBarrier barrier;
    session->run(emitter, barrier, [] { return false; });

    EXPECT_EQ(completed_count, 1);
    EXPECT_EQ(raw_provider->session_creations.load(), 1);
    EXPECT_EQ(raw_provider->last_session_url, server.url("/src.bin"));
    EXPECT_EQ(raw_provider->legacy_download_calls.load(), 0);

    std::ifstream file(out, std::ios::binary);
    std::vector<uint8_t> actual((std::istreambuf_iterator<char>(file)), {});
    EXPECT_EQ(payload, actual);
    std::filesystem::remove(out, ec);
    server.stop();
}

TEST(Ed2kWebSourceContract104eTest, LegacyWebOnlyEntryRejectedWithoutShadowTask) {
    ProtocolRegistry registry;
    auto provider = std::make_unique<CountingHttpProvider>();
    auto* raw_provider = provider.get();
    registry.register_handler(std::move(provider));

    ED2KHandler ed2k;
    ed2k.set_protocol_registry(&registry);
    const std::string link = "ed2k://|file|x.bin|10|" + std::string(32, 'a') +
                             "|s=http://127.0.0.1:1/x.bin|/";
    auto task = std::make_shared<DownloadTask>(9104055u, link, DownloadOptions{});
    EXPECT_THROW(ed2k.download(task, nullptr), falcon::UnsupportedProtocolException);
    EXPECT_EQ(raw_provider->session_creations.load(), 0);
    EXPECT_EQ(raw_provider->legacy_download_calls.load(), 0);
}

} // namespace
