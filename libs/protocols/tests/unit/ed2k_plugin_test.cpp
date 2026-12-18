/**
 * @file ed2k_plugin_test.cpp
 * @brief ED2K (eDonkey2000) 协议插件测试
 *
 * 测试对象有两层：
 * 1. parse_ed2k_file_link 公开解析函数——官方竖线起步形态
 *    ed2k://|file|name|size|hash|/ 及可选字段（sources, 显式 peer /
 *    s= 单源或网页源 / p= 分块哈希 / h= AICH 主哈希）按官方语义分类解析，
 *    格式错误一律拒绝且消息含具体原因（字段语义对齐 aMule ED2KLink.cpp /
 *    eMule CED2KFileLink）；本项目历史无竖线形态 ed2k://file|... 保持兼容。
 * 2. IProtocolHandler 公开接口面：协议名/协议簇/URL 识别/
 *    get_file_info 文件链接解析（文件名/大小真实可观测）/ server 链接拒绝 /
 *    未知任务的 pause/cancel 安全空操作 / 注册表路由。
 * @date 2026-10-10
 */

#include <gtest/gtest.h>

#include "ed2k_plugin.hpp"
#include "ed2k_kad_client.hpp"
#include "ed2k_server_client.hpp"
#include "scripted_http_server.hpp"

#include <falcon/download_engine.hpp>
#include <falcon/download_task.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/protocol_registry.hpp>

#include <algorithm>
#include <array>
#include <filesystem>

using falcon::DownloadOptions;
using falcon::DownloadTask;
using falcon::InvalidURLException;
using falcon::ProtocolRegistry;
using falcon::UnsupportedProtocolException;
using falcon::protocols::ED2KFileLink;
using falcon::protocols::ED2KHandler;
using falcon::protocols::parse_ed2k_file_link;

namespace {

constexpr const char* kMd4Hash = "0123456789ABCDEF0123456789ABCDEF";
// 与 kMd4Hash 逐字节对应（手写期望值，不与被测解码逻辑共用生成路径）
const std::array<uint8_t, 16> kMd4Bytes = {
    0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF,
    0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF,
};

// 类型段紧跟 scheme（无竖线起步）：本项目历史兼容形态
const std::string kFileLinkUrl =
    "ed2k://file|test.txt|123|" + std::string(kMd4Hash) + "|/";
// 官方形态（eMule/aMule 唯一接受的竖线起步形态）
const std::string kOfficialLinkUrl =
    "ed2k://|file|test.txt|123|" + std::string(kMd4Hash) + "|/";

// Wikipedia「ed2k URI scheme」条目样例：文件哈希 / AICH 主哈希 / 分块哈希
constexpr const char* kWikiHash = "965C8DD5C442DEE79AC5092D1DEE012F";
constexpr const char* kWikiHash2 = "83BCCC2EC149E1287F9C6F95AF997D98";
constexpr const char* kWikiAich = "H52BRVWPBBTAED5NXQDH2RJDDAKRUWST";

std::shared_ptr<DownloadTask> make_task(uint64_t id, const std::string& url) {
    return std::make_shared<DownloadTask>(id, url, DownloadOptions{});
}

// get_file_info 返回值带 [[nodiscard]]，EXPECT_THROW 直接收表达式会触发
// 弃用告警；经 lambda 转发让返回值保持"被使用"
template <typename F>
void expect_invalid_url(F&& call) {
    EXPECT_THROW(call(), InvalidURLException);
}

template <typename F>
void expect_unsupported(F&& call) {
    EXPECT_THROW(call(), UnsupportedProtocolException);
}

// 拒绝并核对异常消息含具体原因（拒绝必须可归因，不能只看异常类型）
template <typename F>
void assert_invalid_with(F&& call, const std::string& fragment) {
    try {
        call();
        FAIL() << "expected InvalidURLException containing: " << fragment;
    } catch (const InvalidURLException& e) {
        const std::string message = e.what();
        EXPECT_NE(message.find(fragment), std::string::npos)
            << "message was: " << message;
    }
}

}  // namespace

class ED2KPluginTest : public ::testing::Test {
protected:
    ED2KHandler handler_;
};

TEST_F(ED2KPluginTest, ProtocolName) {
    EXPECT_EQ(handler_.protocol_name(), "ed2k");
}

TEST_F(ED2KPluginTest, SupportedSchemes) {
    auto schemes = handler_.supported_schemes();
    EXPECT_NE(std::find(schemes.begin(), schemes.end(), std::string("ed2k")),
              schemes.end());
}

TEST_F(ED2KPluginTest, CanHandleMatrix) {
    EXPECT_TRUE(handler_.can_handle(kFileLinkUrl));
    EXPECT_TRUE(handler_.can_handle(kOfficialLinkUrl));
    EXPECT_TRUE(handler_.can_handle("ed2k://server|192.168.1.1:4661"));
    EXPECT_FALSE(handler_.can_handle("http://example.com/file.zip"));
    EXPECT_FALSE(handler_.can_handle("magnet:?xt=urn:btih:abc"));
    EXPECT_FALSE(handler_.can_handle(""));
}

TEST_F(ED2KPluginTest, GetFileInfoParsesFileLink) {
    auto info = handler_.get_file_info(kFileLinkUrl, DownloadOptions{});
    // 文件链接的文件名与大小是真实解析结果，非占位
    EXPECT_EQ(info.filename, "test.txt");
    EXPECT_EQ(info.total_size, 123u);
    EXPECT_EQ(info.url, kFileLinkUrl);
    EXPECT_TRUE(info.supports_resume);
}

TEST_F(ED2KPluginTest, GetFileInfoParsesOfficialLeadingPipeForm) {
    // 通行的竖线起步形态（eMule/aMule 唯一接受）：可解析且与历史形态结果一致
    auto info = handler_.get_file_info(kOfficialLinkUrl, DownloadOptions{});
    EXPECT_EQ(info.filename, "test.txt");
    EXPECT_EQ(info.total_size, 123u);
    EXPECT_EQ(info.url, kOfficialLinkUrl);
}

TEST_F(ED2KPluginTest, ExplicitPeerSourceCreatesAttemptScopedTransferSession) {
    auto* provider = dynamic_cast<falcon::ITransferSessionProvider*>(&handler_);
    ASSERT_NE(provider, nullptr);
    falcon::TransferSessionParameters parameters;
    parameters.task = {"ed2k-session-test", 44};
    parameters.generation = 3;
    parameters.url = "ed2k://|file|test.bin|123|" +
                     std::string(kMd4Hash) +
                     "|sources,127.0.0.1:4662|/";
    parameters.output_path = "test.bin";

    auto session = provider->create_session(parameters);

    ASSERT_NE(session, nullptr);
    EXPECT_EQ(session->parameters().task, parameters.task);
    EXPECT_EQ(session->parameters().generation, parameters.generation);
    EXPECT_EQ(session->parameters().output_path, parameters.output_path);
}

TEST_F(ED2KPluginTest, DiscoveryOnlyLinkUsesSessionAndFailsWithoutConfiguredNodes) {
    falcon::protocols::ed2k::ed2k_set_server_list({});
    falcon::protocols::ed2k::ed2k_set_kad_node_list({});
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());

    DownloadOptions options;
    options.output_directory = std::filesystem::temp_directory_path().string();
    options.output_filename = "falcon-ed2k-no-discovery-config.bin";
    const auto output =
        (std::filesystem::temp_directory_path() / options.output_filename).string();
    std::error_code ec;
    std::filesystem::remove(output, ec);
    const auto task = engine.add_task(
        "ed2k://|file|missing.bin|123|0123456789abcdef0123456789abcdef|/",
        options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(10)));
    EXPECT_EQ(falcon::TaskStatus::Failed, task->status());
    EXPECT_NE(std::string::npos,
              task->error_message().find("neither an eD2K server nor a Kad node"));
    EXPECT_FALSE(std::filesystem::exists(output));
}

TEST_F(ED2KPluginTest, GetFileInfoDecodesFilename) {
    // 文件名走 URL 解码：%20 → 空格
    const std::string url =
        std::string("ed2k://file|my%20file.bin|456|") + kMd4Hash + "|/";
    auto info = handler_.get_file_info(url, DownloadOptions{});
    EXPECT_EQ(info.filename, "my file.bin");
    EXPECT_EQ(info.total_size, 456u);
}

TEST_F(ED2KPluginTest, GetFileInfoRejectsMalformedUrls) {
    // 参数不足（缺哈希与尾段）
    expect_invalid_url([&] {
        return handler_.get_file_info("ed2k://file|only|2", DownloadOptions{});
    });
    // 哈希长度非 32
    expect_invalid_url([&] {
        return handler_.get_file_info("ed2k://file|t.txt|1|ABCD|/",
                                      DownloadOptions{});
    });
    // 结构有效但当前上下文不支持的 server 链接保留能力错误类型
    expect_unsupported([&] {
        return handler_.get_file_info("ed2k://server|192.168.1.1:4661",
                                       DownloadOptions{});
    });
    // 非 ed2k 前缀整体拒绝
    expect_invalid_url([&] {
        return handler_.get_file_info("http://example.com/file.zip",
                                       DownloadOptions{});
    });
}

TEST_F(ED2KPluginTest, GetFileInfoPreservesUnsupportedLinkType) {
    try {
        (void)handler_.get_file_info(
            "ed2k://|server|192.168.1.1:4661|/", DownloadOptions{});
        FAIL() << "expected UnsupportedProtocolException";
    } catch (const UnsupportedProtocolException& e) {
        EXPECT_NE(std::string(e.what()).find("server"), std::string::npos);
    }
}

TEST_F(ED2KPluginTest, UnsupportedLinkDoesNotCreateEmptyOutput) {
    using falcon::testscripts::TempDir;
    TempDir dir;
    const auto output = dir.path() / "unsupported.bin";
    DownloadOptions options;
    options.output_directory = dir.string();
    options.output_filename = output.filename().string();
    auto task = std::make_shared<DownloadTask>(
        987654322u, "ed2k://|server|192.168.1.1:4661|/", options);
    task->set_output_path(output.string());

    EXPECT_THROW(handler_.download(task, nullptr), UnsupportedProtocolException);
    EXPECT_EQ(task->status(), falcon::TaskStatus::Failed);
    EXPECT_FALSE(std::filesystem::exists(output));
}

//==============================================================================
// parse_ed2k_file_link：官方格式分类解析（验收四类样例）
//==============================================================================

TEST(ED2KLinkParseTest, ParsesOfficialBaseLink) {
    const ED2KFileLink link = parse_ed2k_file_link(kOfficialLinkUrl);
    EXPECT_EQ(link.filename, "test.txt");
    EXPECT_EQ(link.file_size, 123u);
    EXPECT_EQ(link.hash, kMd4Bytes);
    EXPECT_TRUE(link.sources.empty());
    EXPECT_TRUE(link.web_sources.empty());
    EXPECT_TRUE(link.block_hashes.empty());
    EXPECT_TRUE(link.aich_master_hash.empty());
}

TEST(ED2KLinkParseTest, LegacyFormParsesSameAsOfficial) {
    // 历史无竖线形态保持兼容，解析结果与官方形态一致
    const ED2KFileLink link = parse_ed2k_file_link(kFileLinkUrl);
    EXPECT_EQ(link.filename, "test.txt");
    EXPECT_EQ(link.file_size, 123u);
    EXPECT_EQ(link.hash, kMd4Bytes);
}

TEST(ED2KLinkParseTest, KeepsPlusSignInFilename) {
    // 文件名 '+' 是合法字面字符，不按表单编码转空格
    const ED2KFileLink link =
        parse_ed2k_file_link("ed2k://|file|a+b.txt|1|" + std::string(kMd4Hash) +
                             "|/");
    EXPECT_EQ(link.filename, "a+b.txt");
}

TEST(ED2KLinkParseTest, DecodesPercentEncodedFilename) {
    const ED2KFileLink link = parse_ed2k_file_link(
        "ed2k://|file|my%20file%2Bname.bin|7|" + std::string(kMd4Hash) + "|/");
    EXPECT_EQ(link.filename, "my file+name.bin");
}

TEST(ED2KLinkParseTest, ParsesExplicitPeerSourcesField) {
    // sources, 多项逗号分隔；含混淆能力项（0x80 位须带 sourcehash）
    const std::string url =
        "ed2k://|file|t.bin|9|" + std::string(kMd4Hash) +
        "|/|sources,192.168.1.2:4662,10.0.0.7:8080:16,"
        "10.0.0.8:4665:176:00112233445566778899AABBCCDDEEFF|/";
    const ED2KFileLink link = parse_ed2k_file_link(url);
    ASSERT_EQ(link.sources.size(), 3u);
    EXPECT_EQ(link.sources[0].address, "192.168.1.2");
    EXPECT_EQ(link.sources[0].port, static_cast<uint16_t>(4662));
    EXPECT_TRUE(link.sources[0].crypt_options.empty());
    EXPECT_EQ(link.sources[1].address, "10.0.0.7");
    EXPECT_EQ(link.sources[1].port, static_cast<uint16_t>(8080));
    EXPECT_EQ(link.sources[1].crypt_options, "16");
    EXPECT_TRUE(link.sources[1].source_hash.empty());
    EXPECT_EQ(link.sources[2].port, static_cast<uint16_t>(4665));
    EXPECT_EQ(link.sources[2].crypt_options, "176");
    EXPECT_EQ(link.sources[2].source_hash, "00112233445566778899AABBCCDDEEFF");
    EXPECT_TRUE(link.web_sources.empty());
}

TEST(ED2KLinkParseTest, ClassifiesSingleSourceFieldByShape) {
    // s= 值为 http(s):// → 网页源；否则 → peer 源
    const std::string url =
        "ed2k://|file|t.bin|9|" + std::string(kMd4Hash) +
        "|/|s=192.168.1.3:4663|s=http://example.com/get/abc|/"
        "|s=https://mirror.example.net/f.bin|/";
    const ED2KFileLink link = parse_ed2k_file_link(url);
    ASSERT_EQ(link.sources.size(), 1u);
    EXPECT_EQ(link.sources[0].address, "192.168.1.3");
    EXPECT_EQ(link.sources[0].port, static_cast<uint16_t>(4663));
    ASSERT_EQ(link.web_sources.size(), 2u);
    EXPECT_EQ(link.web_sources[0], "http://example.com/get/abc");
    EXPECT_EQ(link.web_sources[1], "https://mirror.example.net/f.bin");
}

TEST(ED2KLinkParseTest, ParsesBlockHashesField) {
    // Wikipedia 样例：p= 分号段冒号分隔；首段按 aMule 惯例为文件哈希本身
    const std::string url =
        "ed2k://|file|E2Diet.flv|2626880|" + std::string(kWikiHash) +
        "|/|p=" + std::string(kWikiHash) + ":" + std::string(kWikiHash2) + "|/";
    const ED2KFileLink link = parse_ed2k_file_link(url);
    ASSERT_EQ(link.block_hashes.size(), 2u);
    EXPECT_EQ(link.block_hashes[0], link.hash);  // 首段 == 文件哈希
    // 第二段与首段逐字节不同（防段间串扰）
    EXPECT_NE(link.block_hashes[1], link.block_hashes[0]);
}

TEST(ED2KLinkParseTest, ParsesBlockHashBytesExactly) {
    const std::array<uint8_t, 16> kWikiHash2Bytes = {
        0x83, 0xBC, 0xCC, 0x2E, 0xC1, 0x49, 0xE1, 0x28,
        0x7F, 0x9C, 0x6F, 0x95, 0xAF, 0x99, 0x7D, 0x98,
    };
    const std::string url = "ed2k://|file|t.bin|1|" + std::string(kWikiHash) +
                            "|/|p=" + std::string(kWikiHash2) + "|/";
    const ED2KFileLink link = parse_ed2k_file_link(url);
    ASSERT_EQ(link.block_hashes.size(), 1u);
    EXPECT_EQ(link.block_hashes[0], kWikiHash2Bytes);
}

TEST(ED2KLinkParseTest, ParsesAichMasterHash) {
    // Wikipedia 样例：h= 为 32 字符 base32
    const std::string url = "ed2k://|file|The_Engine_2_Diet.flv|2626880|" +
                            std::string(kWikiHash) + "|h=" +
                            std::string(kWikiAich) + "|/";
    const ED2KFileLink link = parse_ed2k_file_link(url);
    EXPECT_EQ(link.aich_master_hash, kWikiAich);
}

TEST(ED2KLinkParseTest, NormalizesAichHashCase) {
    const std::string lower = "h52brvwpbbtaed5nxqdh2rjddakruwst";
    const std::string url = "ed2k://|file|t.bin|1|" + std::string(kWikiHash) +
                            "|h=" + lower + "|/";
    const ED2KFileLink link = parse_ed2k_file_link(url);
    EXPECT_EQ(link.aich_master_hash, kWikiAich);
}

TEST(ED2KLinkParseTest, ParsesFullOfficialLinkWithAllFields) {
    // 全字段样例：官方扩展跟在首个 / 之后，逐段竖线分隔
    const std::string url =
        "ed2k://|file|E2Diet.flv|2626880|" + std::string(kWikiHash) +
        "|/|sources,202.89.123.6:4662|p=" + std::string(kWikiHash) + ":" +
        std::string(kWikiHash2) + "|h=" + std::string(kWikiAich) +
        "|s=http://example.com/e2diet.flv|/";
    const ED2KFileLink link = parse_ed2k_file_link(url);
    EXPECT_EQ(link.filename, "E2Diet.flv");
    EXPECT_EQ(link.file_size, 2626880u);
    ASSERT_EQ(link.sources.size(), 1u);
    EXPECT_EQ(link.sources[0].address, "202.89.123.6");
    EXPECT_EQ(link.sources[0].port, static_cast<uint16_t>(4662));
    ASSERT_EQ(link.web_sources.size(), 1u);
    EXPECT_EQ(link.web_sources[0], "http://example.com/e2diet.flv");
    ASSERT_EQ(link.block_hashes.size(), 2u);
    EXPECT_EQ(link.aich_master_hash, kWikiAich);
}

//==============================================================================
// parse_ed2k_file_link：格式错误明确拒绝（消息含具体原因）
//==============================================================================

TEST(ED2KLinkParseTest, RejectsNonEd2kOrBrokenPrefix) {
    assert_invalid_with([] { return parse_ed2k_file_link(""); },
                        "Invalid ED2K URL format");
    assert_invalid_with(
        [] { return parse_ed2k_file_link("http://example.com/f.zip"); },
        "Invalid ED2K URL format");
    assert_invalid_with([] { return parse_ed2k_file_link("ed2k:file|a|1|x|/"); },
                        "Invalid ED2K URL format");
}

TEST(ED2KLinkParseTest, RejectsUnsupportedLinkTypes) {
    try {
        (void)parse_ed2k_file_link("ed2k://|server|192.168.1.1:4661|/");
        FAIL() << "expected UnsupportedProtocolException";
    } catch (const UnsupportedProtocolException&) {
        // server 链接在解析层即明确不支持
    }
    try {
        (void)parse_ed2k_file_link("ed2k://|serverlist|1.2.3.4:4661|/");
        FAIL() << "expected UnsupportedProtocolException";
    } catch (const UnsupportedProtocolException&) {
    }
    assert_invalid_with([] { return parse_ed2k_file_link("ed2k://|foo|bar|/"); },
                        "Unsupported ED2K link type: foo");
}

TEST(ED2KLinkParseTest, RejectsBadSize) {
    // 大小为 0 / 非数字 / 空 / 溢出
    assert_invalid_with(
        [&] { return parse_ed2k_file_link("ed2k://|file|t.bin|0|" +
                                          std::string(kMd4Hash) + "|/"); },
        "size must be positive");
    assert_invalid_with(
        [&] { return parse_ed2k_file_link("ed2k://|file|t.bin|12x|" +
                                          std::string(kMd4Hash) + "|/"); },
        "Invalid ED2K file size");
    assert_invalid_with(
        [&] { return parse_ed2k_file_link("ed2k://|file|t.bin||" +
                                          std::string(kMd4Hash) + "|/"); },
        "Invalid ED2K file size");
    assert_invalid_with(
        [&] {
            return parse_ed2k_file_link("ed2k://|file|t.bin|99999999999999999999|" +
                                        std::string(kMd4Hash) + "|/");
        },
        "out of range");
}

TEST(ED2KLinkParseTest, RejectsBadHash) {
    // 哈希长度 31 / 非 32 位 / 含非十六进制字符
    assert_invalid_with(
        [&] { return parse_ed2k_file_link("ed2k://|file|t.bin|1|0123456789ABCDEF0123456789ABCDE|/"); },
        "expected 32 hex digits");
    assert_invalid_with(
        [&] { return parse_ed2k_file_link("ed2k://|file|t.bin|1|" +
                                          std::string(32, 'G') + "|/"); },
        "expected 32 hex digits");
    assert_invalid_with(
        [&] { return parse_ed2k_file_link("ed2k://|file|t.bin|1||/"); },
        "expected 32 hex digits");
}

TEST(ED2KLinkParseTest, RejectsEmptyNameAndFieldsAndBadTermination) {
    // 空文件名
    assert_invalid_with(
        [&] { return parse_ed2k_file_link("ed2k://|file||1|" +
                                          std::string(kMd4Hash) + "|/"); },
        "empty file name");
    // 空字段段（双竖线）
    assert_invalid_with(
        [&] { return parse_ed2k_file_link("ed2k://|file|t.bin|1|" +
                                          std::string(kMd4Hash) + "||/"); },
        "empty field");
    // 缺尾段 "/"（段数足但末段非 "/"）
    assert_invalid_with(
        [&] { return parse_ed2k_file_link("ed2k://|file|t.bin|1|" +
                                          std::string(kMd4Hash) + "|/|"); },
        "must end with '/'");
    // 必备字段不足
    assert_invalid_with(
        [&] { return parse_ed2k_file_link("ed2k://|file|t.bin|1"); },
        "Insufficient ED2K file link parameters");
    // 尾段之后混入未知字段
    assert_invalid_with(
        [&] { return parse_ed2k_file_link("ed2k://|file|t.bin|1|" +
                                          std::string(kMd4Hash) + "|/|x=1|/"); },
        "Unknown ED2K link field");
}

TEST(ED2KLinkParseTest, RejectsBadSourceEntries) {
    const std::string base = "ed2k://|file|t.bin|1|" + std::string(kMd4Hash) + "|/";
    // 端口 0 / 70000 / 空 / 缺端口
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|sources,10.0.0.1:0|/");
    }, "port");
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|sources,10.0.0.1:70000|/");
    }, "port");
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|sources,10.0.0.1:|/");
    }, "port");
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|sources,10.0.0.1|/");
    }, "addr:port");
    // 负端口 / 段数超限 / 空地址
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|sources,10.0.0.1:-1|/");
    }, "port");
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|sources,a:1:b:2:3|/");
    }, "addr:port");
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|sources,:4662|/");
    }, "empty address");
    // 空条目
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|sources,,|/");
    }, "empty source entry");
    // 混淆位（0x80）必须携带 sourcehash；cryptoptions 必须是数字
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|sources,10.0.0.1:4662:176|/");
    }, "requires a source hash");
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|sources,10.0.0.1:4662:abc|/");
    }, "crypt options");
    // s= 空值
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|s=|/");
    }, "empty source field");
}

TEST(ED2KLinkParseTest, RejectsBadBlockHashesAndAich) {
    const std::string base = "ed2k://|file|t.bin|1|" + std::string(kMd4Hash) + "|/";
    // p= 段非十六进制 / 长度不足 / 空段
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|p=" + std::string(32, 'Z') + "|/");
    }, "block hash");
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|p=ABCD|/");
    }, "block hash");
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|p=" + std::string(kMd4Hash) + "::|/");
    }, "block hash");
    // h= 长度非 32 / 含非 base32 字符（0/1/8/9 不在字母表）
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|h=" + std::string(31, 'A') + "|/");
    }, "expected 32 base32 chars");
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|h=" + std::string(32, '0') + "|/");
    }, "non-base32 char");
    // h= 重复
    assert_invalid_with([&] {
        return parse_ed2k_file_link(base + "|h=" + std::string(kWikiAich) +
                                    "|h=" + std::string(kWikiAich) + "|/");
    }, "duplicate AICH field");
}

//==============================================================================
// IProtocolHandler 接口面（续）
//==============================================================================

TEST_F(ED2KPluginTest, PauseAndCancelUnknownTaskAreSafeNoOps) {
    auto task = make_task(987654321u, kFileLinkUrl);
    EXPECT_NO_THROW(handler_.pause(task));
    EXPECT_NO_THROW(handler_.resume(task, nullptr));
    EXPECT_NO_THROW(handler_.cancel(task));
}

TEST_F(ED2KPluginTest, SupportsResumeAndPriority) {
    EXPECT_TRUE(handler_.supports_resume());
    EXPECT_EQ(handler_.priority(), 30);
}

TEST_F(ED2KPluginTest, RegistryRoutesEd2kUrlsToHandler) {
    ProtocolRegistry registry;
    registry.register_handler(std::make_unique<ED2KHandler>());
    EXPECT_EQ(registry.get_handler_for_url(kFileLinkUrl)->protocol_name(),
              "ed2k");
    EXPECT_EQ(registry.get_handler_for_url(kOfficialLinkUrl)->protocol_name(),
              "ed2k");
    EXPECT_EQ(registry.get_handler_for_url("http://example.com/file.zip"),
              nullptr);
}
