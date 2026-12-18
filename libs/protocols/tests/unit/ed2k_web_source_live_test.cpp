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
#include <falcon/download_task.hpp>
#include <falcon/protocol_registry.hpp>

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

TEST(Ed2kWebSourceLiveTest, WebSourceThroughRealHttpHandler)
{
    const char* url = std::getenv("FALCON_ED2K_LIVE_WEB_URL");
    const char* size = std::getenv("FALCON_ED2K_LIVE_WEB_SIZE");
    const char* md4hex = std::getenv("FALCON_ED2K_LIVE_WEB_MD4");
    if (url == nullptr || size == nullptr || md4hex == nullptr) {
        GTEST_SKIP() << "live web source env not set";
    }

    const std::string link = "ed2k://|file|web-live.bin|" + std::string(size) +
                             "|" + std::string(md4hex) + "|s=" + url + "|/";

    ProtocolRegistry registry;
    registry.register_handler(create_http_handler());
    ED2KHandler handler;
    handler.set_protocol_registry(&registry);

    auto task = std::make_shared<DownloadTask>(9201001u, link,
                                               DownloadOptions{});
    const std::string out = "/tmp/falcon-ed2k-web-live.out";
    task->set_output_path(out);
    std::remove(out.c_str());

    handler.download(task, nullptr);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(60);
    while (task->status() != TaskStatus::Completed &&
           task->status() != TaskStatus::Failed &&
           task->status() != TaskStatus::Cancelled &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    ASSERT_EQ(TaskStatus::Completed, task->status())
        << task->error_message();

    // 链接声明的字节数 + MD4 已由插件校验通过；此处再对种子逐字节比对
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
        EXPECT_EQ(0, std::memcmp(want.data(), have.data(), want.size()))
            << "downloaded bytes diverge from shared source";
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

} // namespace
