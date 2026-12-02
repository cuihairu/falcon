// SMB 浏览器测试（解析/工厂注册 + 真实 samba 连接分类走查，todo NAS-006）。
//
// libsmb2 无可进程内自托管的服务端（smbd 需 root/系统级部署，形态与
// sshd 夹具不同），真实连接走查由外部 samba 容器 + 环境变量承担：
//
//   docker run -d --name falcon-samba -p 1445:445 \
//       -v /tmp/falcon-smb-data:/mount:z dperson/samba \
//       -u "alice;badpass" -s "data;/mount;yes;no;no;all;alice;none"
//
//   FALCON_SMB_TEST_URL='smb://alice:badpass@127.0.0.1:1445/data'
//   FALCON_SMB_TEST_URL_BADPASS='smb://alice:wrong@127.0.0.1:1445/data'
//   FALCON_SMB_TEST_HOSTDIR=/tmp/falcon-smb-data   # 可选：夹具自播种
//
// 连接分类（Connected/Unreachable/AuthRejected/Failed）以真实服务器
// 响应钉死；环境变量缺失 → GTEST_SKIP（CI/无 docker 环境只跑解析面）。

#include <falcon/storage/smb_browser.hpp>
#include <falcon/storage/resource_browser.hpp>

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if !defined(_WIN32) && defined(FALCON_ENABLE_STORAGE_SMB)

namespace fs = std::filesystem;
using namespace falcon;

namespace {

/// 环境变量读取（缺失/空 = 空串）
std::string env_or_empty(const char* name) {
    const char* value = std::getenv(name);
    return (value && *value) ? std::string(value) : std::string();
}

/// 夹具自播种：HOSTDIR（容器 bind-mount 的宿主目录）内保证
/// probe.txt（17B）与 subdir/nested.txt 在位，删除残留测试产物
void seed_host_dir(const std::string& host_dir) {
    if (host_dir.empty()) return;
    std::error_code ec;
    fs::create_directories(host_dir + "/subdir", ec);
    std::ofstream(host_dir + "/probe.txt", std::ios::binary)
        << "hello from samba";  // 16B，list 断言锚点
    std::ofstream(host_dir + "/subdir/nested.txt", std::ios::binary)
        << "nested";  // 6B，stat 断言锚点
}

} // namespace

// ---------------------------------------------------------------------------
// SmbUrlParser
// ---------------------------------------------------------------------------
TEST(SmbUrlParserTest, ParsesDomainUserPassPortShareAndPath) {
    const SmbUrl url = SmbUrlParser::parse(
        "smb://CORP;alice:secret%40pass@192.168.1.20:2445/data/volumes/share");
    EXPECT_EQ(url.domain, "CORP");
    EXPECT_EQ(url.username, "alice");
    EXPECT_EQ(url.password, "secret@pass");
    EXPECT_EQ(url.host, "192.168.1.20");
    EXPECT_EQ(url.port, 2445);
    EXPECT_EQ(url.share, "data");
    EXPECT_EQ(url.path, "/volumes/share");
}

TEST(SmbUrlParserTest, DefaultsPortAndKeepsPlusLiteral) {
    const SmbUrl url =
        SmbUrlParser::parse("smb://bob:p+ss@nas.local/public");
    EXPECT_EQ(url.username, "bob");
    EXPECT_EQ(url.password, "p+ss");  // '+' 原样保留（非表单语义）
    EXPECT_EQ(url.host, "nas.local");
    EXPECT_EQ(url.port, 445);  // 空省略 = 445
    EXPECT_EQ(url.share, "public");
    EXPECT_EQ(url.path, "");
}

TEST(SmbUrlParserTest, ParsesIpv6Host) {
    const SmbUrl url = SmbUrlParser::parse(
        "smb://alice:pw@[fe80::1]:1445/media");
    EXPECT_EQ(url.host, "fe80::1");
    EXPECT_EQ(url.port, 1445);
    EXPECT_EQ(url.share, "media");
}

TEST(SmbUrlParserTest, MissingShareYieldsEmptyShare) {
    // 浏览端点可无 share（SMB 语义：无共享名无法定位根——解析仍合法，
    // 连接期快速失败报「未指定共享」；与 SFTP 缺省根目录不同）
    const SmbUrl url = SmbUrlParser::parse("smb://nas.local");
    EXPECT_EQ(url.host, "nas.local");
    EXPECT_EQ(url.share, "");
    EXPECT_EQ(url.path, "");
}

TEST(SmbUrlParserTest, RejectsBadUrls) {
    EXPECT_EQ(SmbUrlParser::parse("http://host/data").host, "");
    EXPECT_EQ(SmbUrlParser::parse("smb://").host, "");
    EXPECT_EQ(SmbUrlParser::parse("smb://host:0/data").host, "");
    EXPECT_EQ(SmbUrlParser::parse("smb://host:99999/data").host, "");
    EXPECT_EQ(SmbUrlParser::parse("smb://host:abc/data").host, "");
    EXPECT_EQ(SmbUrlParser::parse("smb://[fe80::1/data").host, "");
    EXPECT_EQ(SmbUrlParser::parse("smb://user@/data").host, "");
}

// ---------------------------------------------------------------------------
// 工厂注册与未连接安全
// ---------------------------------------------------------------------------
TEST(SmbBrowserTest, FactoryRegistrationAndCanHandle) {
    ASSERT_TRUE(BrowserFactory::is_supported("smb"));
    auto browser = BrowserFactory::create_browser("smb");
    ASSERT_NE(browser, nullptr);
    EXPECT_EQ(browser->get_name(), "SMB");

    EXPECT_TRUE(browser->can_handle("smb://nas/data"));
    EXPECT_TRUE(browser->can_handle("SMB://NAS/DATA"));  // scheme 大小写不敏感
    EXPECT_FALSE(browser->can_handle("sftp://nas/data"));
    EXPECT_FALSE(browser->supports_upload());

    // 未连接调用安全（返回空/false，不崩溃）
    EXPECT_TRUE(browser->list_directory("/").empty());
    EXPECT_FALSE(browser->exists("/x"));
    EXPECT_FALSE(browser->remove("/x"));
}

// ---------------------------------------------------------------------------
// 真实 samba 走查（环境变量缺省 → GTEST_SKIP）
// ---------------------------------------------------------------------------
class SmbBrowserSambaTest : public ::testing::Test {
protected:
    void SetUp() override {
        url_ = env_or_empty("FALCON_SMB_TEST_URL");
        if (url_.empty()) {
            GTEST_SKIP() << "FALCON_SMB_TEST_URL not set (samba walkthrough "
                            "skipped; see file header for the docker recipe)";
        }
        seed_host_dir(env_or_empty("FALCON_SMB_TEST_HOSTDIR"));
    }

    std::string url_;
};

TEST_F(SmbBrowserSambaTest, ConnectListStatAndFilter) {
    SmbBrowser browser;
    ASSERT_TRUE(browser.connect(url_));
    EXPECT_EQ(browser.last_connection_status(), ConnectionStatus::Connected);

    const std::vector<RemoteResource> root = browser.list_directory("/");
    ASSERT_EQ(root.size(), 2u);  // probe.txt + subdir
    EXPECT_EQ(root[0].name, "probe.txt");
    EXPECT_EQ(root[0].type, ResourceType::File);
    EXPECT_EQ(root[0].size, 16u);
    EXPECT_EQ(root[1].name, "subdir");
    EXPECT_EQ(root[1].type, ResourceType::Directory);

    // 共享子目录：列表 + stat + exists
    const std::vector<RemoteResource> sub = browser.list_directory("/subdir");
    ASSERT_EQ(sub.size(), 1u);
    EXPECT_EQ(sub[0].name, "nested.txt");
    EXPECT_EQ(sub[0].size, 6u);

    const RemoteResource info = browser.get_resource_info("/subdir/nested.txt");
    EXPECT_EQ(info.name, "nested.txt");
    EXPECT_EQ(info.type, ResourceType::File);
    EXPECT_EQ(info.size, 6u);
    EXPECT_TRUE(browser.exists("/probe.txt"));
    EXPECT_FALSE(browser.exists("/no/such"));
    EXPECT_TRUE(browser.change_directory("/subdir"));
    EXPECT_EQ(browser.get_current_directory(), "/subdir");
    EXPECT_TRUE(browser.change_directory("/"));

    // 过滤与隐藏语义（与 WebDAV/SFTP 浏览器同款）
    ListOptions options;
    options.filter = "*.txt";
    const std::vector<RemoteResource> filtered = browser.list_directory("/", options);
    ASSERT_EQ(filtered.size(), 1u);
    EXPECT_EQ(filtered[0].name, "probe.txt");
}

TEST_F(SmbBrowserSambaTest, FileOperationsRoundtrip) {
    SmbBrowser browser;
    ASSERT_TRUE(browser.connect(url_));

    // 目录族操作（只动本测试自建的目录，可重复执行）
    EXPECT_TRUE(browser.create_directory("/fops/a/b", /*recursive=*/true));
    EXPECT_TRUE(browser.exists("/fops/a/b"));

    EXPECT_TRUE(browser.rename("/fops/a/b", "/fops/a/b2"));
    EXPECT_FALSE(browser.exists("/fops/a/b"));
    EXPECT_TRUE(browser.exists("/fops/a/b2"));

    EXPECT_TRUE(browser.remove("/fops/a", /*recursive=*/true));
    EXPECT_FALSE(browser.exists("/fops/a"));

    // 非递归删除非空目录失败且不毁子项（libsmb2 rmdir 用 DELETE_ON_CLOSE，
    // samba 对非空目录整树删除——浏览器契约要求客户端自证为空，此处
    // 即防复发锚点）
    EXPECT_TRUE(browser.create_directory("/fops/outer/inner", true));
    EXPECT_FALSE(browser.remove("/fops/outer", /*recursive=*/false));
    EXPECT_TRUE(browser.exists("/fops/outer/inner"));  // 子项幸存
    EXPECT_TRUE(browser.remove("/fops", /*recursive=*/true));
    EXPECT_FALSE(browser.exists("/fops"));

    EXPECT_FALSE(browser.remove("/", /*recursive=*/true));  // 共享根拒删
}

TEST_F(SmbBrowserSambaTest, QuotaShapeContract) {
    SmbBrowser browser;
    ASSERT_TRUE(browser.connect(url_));
    // samba 未实现 FS_FULL_SIZE_INFO 时返回空 map；实现了则键齐全
    const std::map<std::string, uint64_t> quota = browser.get_quota_info();
    if (!quota.empty()) {
        EXPECT_GT(quota.at("total"), 0u);
        EXPECT_EQ(quota.count("used"), 1u);
        EXPECT_EQ(quota.count("available"), 1u);
    }
}

TEST_F(SmbBrowserSambaTest, WrongPasswordAuthRejected) {
    const std::string badpass = env_or_empty("FALCON_SMB_TEST_URL_BADPASS");
    if (badpass.empty()) {
        GTEST_SKIP() << "FALCON_SMB_TEST_URL_BADPASS not set";
    }
    SmbBrowser browser;
    EXPECT_FALSE(browser.connect(badpass));
    // libsmb2 把 LOGON_FAILURE 映射成 -ECONNREFUSED/-111：分类不得误判
    // Unreachable（errno 不可靠，NT 状态串优先——本断言即防复发锚点）
    EXPECT_EQ(browser.last_connection_status(), ConnectionStatus::AuthRejected);
}

TEST_F(SmbBrowserSambaTest, UnreachableOnClosedPort) {
    SmbBrowser browser;
    EXPECT_FALSE(browser.connect("smb://alice:pw@127.0.0.1:1/data"));
    EXPECT_EQ(browser.last_connection_status(), ConnectionStatus::Unreachable);
}

TEST_F(SmbBrowserSambaTest, MissingShareFailsFastWithClearMessage) {
    SmbBrowser browser;
    // 解析合法但无共享名：快速失败（Failed），不发起连接
    EXPECT_FALSE(browser.connect("smb://127.0.0.1:1"));
    EXPECT_EQ(browser.last_connection_status(), ConnectionStatus::Failed);
}

#else

TEST(SmbBrowserStubTest, SkippedWithoutLibsmb2OrPosix) {
    GTEST_SKIP() << "SMB browser not built (non-POSIX or libsmb2 missing)";
}

#endif
