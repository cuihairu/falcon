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

#include <falcon/download_task.hpp>
#include <falcon/protocol_registry.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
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

} // namespace
