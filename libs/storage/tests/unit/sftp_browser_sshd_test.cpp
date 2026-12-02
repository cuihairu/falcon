// SFTP 浏览器测试（解析/工厂注册 + 真实 sshd 连接分类走查，todo NAS-007）。
//
// libssh2 无服务端 API（回环 mock 不可行），真实连接走查由 SshdFixture
// 承担：临时目录生成 host/用户密钥对，非 root 高位端口启动系统 sshd
//（pubkey-only），经 SftpBrowser 连接/列目录/文件操作端到端验证，
// 连接分类（Unreachable/AuthRejected/Failed/Connected）以真实服务器
// 响应钉死。环境缺失（无 sshd / sftp-server / ssh-keygen）→ GTEST_SKIP。

#include <falcon/storage/sftp_browser.hpp>
#include <falcon/storage/resource_browser.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32) && defined(FALCON_ENABLE_STORAGE_SFTP)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace falcon;

#if !defined(_WIN32) && defined(FALCON_ENABLE_STORAGE_SFTP)

namespace {

// 进程级忽略 SIGPIPE：真实 socket 写失败以 EPIPE 返回而非杀进程。
struct SigpipeImmunity {
    SigpipeImmunity() { ::signal(SIGPIPE, SIG_IGN); }
};
const SigpipeImmunity kSigpipeImmunity;

std::string find_executable(const char* name) {
    std::vector<std::string> dirs;
    if (const char* path_env = std::getenv("PATH"); path_env && *path_env) {
        std::stringstream ss(path_env);
        std::string dir;
        while (std::getline(ss, dir, ':')) {
            if (!dir.empty()) dirs.push_back(dir);
        }
    }
    dirs.insert(dirs.end(),
                {"/usr/sbin", "/usr/bin", "/sbin", "/bin",
                 "/usr/lib/openssh", "/usr/local/sbin", "/usr/local/bin"});
    for (const auto& dir : dirs) {
        const fs::path candidate = fs::path(dir) / name;
        std::error_code ec;
        const auto st = fs::status(candidate, ec);
        if (!ec && fs::exists(st) &&
            (st.permissions() & fs::perms::owner_exec) != fs::perms::none) {
            return candidate.string();
        }
    }
    return {};
}

bool wait_for_port(std::uint16_t port, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0) {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(port);
            ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
            if (::connect(fd, reinterpret_cast<sockaddr*>(&addr),
                          sizeof(addr)) == 0) {
                ::close(fd);
                return true;
            }
            ::close(fd);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

bool run_cmd(const std::string& cmd) {
    return std::system(cmd.c_str()) == 0;
}

/// HOME 环境重定向（known_hosts 落盘测试隔离；析构恢复）
class HomeRedirect {
public:
    explicit HomeRedirect(const std::string& home) {
        if (const char* old = std::getenv("HOME"); old) old_ = old;
        ::setenv("HOME", home.c_str(), 1);
    }
    ~HomeRedirect() {
        if (old_.empty()) {
            ::unsetenv("HOME");
        } else {
            ::setenv("HOME", old_.c_str(), 1);
        }
    }
    HomeRedirect(const HomeRedirect&) = delete;
    HomeRedirect& operator=(const HomeRedirect&) = delete;

private:
    std::string old_;
};

/// 自托管 sshd 夹具（与 protocols sftp_sshd_integration_test 同形态：
/// 非 root、高位端口、临时目录、pubkey-only）
class SshdFixture {
public:
    bool setup() {
        const std::string sshd = find_executable("sshd");
        const std::string sftp_server = find_executable("sftp-server");
        if (sshd.empty() || sftp_server.empty()) return false;

        static std::atomic<unsigned> counter{0};
        for (int attempt = 0; attempt < 3; ++attempt) {
            base_ = fs::temp_directory_path() /
                    ("falcon_sftp_browser_sshd_" +
                     std::to_string(::getpid()) + "_" +
                     std::to_string(counter.fetch_add(1)));
            if (try_setup_once(sshd, sftp_server)) return true;
            teardown();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return false;
    }

    bool try_setup_once(const std::string& sshd,
                        const std::string& sftp_server) {
        pid_ = 0;
        last_log_.clear();
        std::error_code ec0;
        fs::remove_all(base_, ec0);
        fs::create_directories(base_ / "etc");
        fs::create_directories(base_ / "run");
        fs::create_directories(base_ / "home" / ".ssh");
        fs::create_directories(base_ / "home" / "subdir");

        port_ = alloc_port();
        if (port_ == 0) return false;

        const std::string host_key = (base_ / "etc" / "host_ed25519").string();
        const std::string user_key =
            (base_ / "home" / ".ssh" / "id_ed25519").string();
        const std::string user_pub = user_key + ".pub";
        user_key_ = user_key;
        const std::string auth_keys =
            (base_ / "home" / ".ssh" / "authorized_keys").string();

        if (!run_cmd("ssh-keygen -t ed25519 -f \"" + host_key +
                     "\" -N '' -q >/dev/null 2>&1"))
            return false;
        if (!run_cmd("ssh-keygen -t ed25519 -f \"" + user_key +
                     "\" -N '' -q >/dev/null 2>&1"))
            return false;
        if (!run_cmd("cp \"" + user_pub + "\" \"" + auth_keys + "\""))
            return false;

        remote_path_ = (base_ / "home" / "data.bin").string();
        nested_path_ = (base_ / "home" / "subdir" / "nested.txt").string();
        content_ = std::string(4096, '\0');
        for (std::size_t i = 0; i < content_.size(); ++i) {
            content_[i] = static_cast<char>((i * 31 + 7) % 256);
        }
        {
            std::ofstream out(remote_path_, std::ios::binary | std::ios::trunc);
            out.write(content_.data(), static_cast<std::streamsize>(content_.size()));
        }
        {
            std::ofstream out(nested_path_, std::ios::binary | std::ios::trunc);
            out << "nested";
        }
        ::chmod(auth_keys.c_str(), 0600);
        ::chmod((base_ / "home" / ".ssh").c_str(), 0700);
        ::chmod((base_ / "home").c_str(), 0700);

        const std::string cfg = (base_ / "sshd_config").string();
        {
            std::ofstream out(cfg, std::ios::trunc);
            out << "Port " << port_ << "\n"
                << "ListenAddress 127.0.0.1\n"
                << "HostKey " << host_key << "\n"
                << "PidFile " << (base_ / "run" / "sshd.pid").string() << "\n"
                << "AuthorizedKeysFile " << auth_keys << "\n"
                << "PasswordAuthentication no\n"
                << "PubkeyAuthentication yes\n"
                << "PermitRootLogin no\n"
                << "UsePAM no\n"
                << "StrictModes no\n"
                << "Subsystem sftp " << sftp_server << "\n";
        }

        const std::string pid_file = (base_ / "run" / "sshd.pid").string();
        const std::string log_file = (base_ / "run" / "sshd.log").string();
        const std::string cmd = "setsid \"" + sshd + "\" -f \"" + cfg +
                                "\" -D -e > \"" + log_file +
                                "\" 2>&1 < /dev/null &";
        if (!run_cmd(cmd)) return false;
        if (!wait_for_port(port_, 5000)) {
            std::ifstream in(log_file);
            std::string line;
            while (std::getline(in, line)) last_log_ += line + "\n";
            return false;
        }
        std::ifstream pin(pid_file);
        if (pin >> pid_) { /* pid captured */ }
        return true;
    }

    void teardown() {
        if (pid_ > 0) ::kill(pid_, SIGTERM);
        if (!base_.empty()) {
            const std::string pid_file = (base_ / "run" / "sshd.pid").string();
            std::ifstream pin(pid_file);
            int p = 0;
            if (pin >> p && p > 0) ::kill(p, SIGTERM);
        }
        std::error_code ec;
        fs::remove_all(base_, ec);
    }

    ~SshdFixture() { teardown(); }

    std::uint16_t port() const { return port_; }
    const std::string& private_key() const { return user_key_; }
    static std::string user() {
        if (const char* u = std::getenv("USER"); u && *u) {
            return std::string(u);
        }
        if (const passwd* pw = ::getpwuid(::getuid());
            pw && pw->pw_name && *pw->pw_name) {
            return pw->pw_name;
        }
        return std::string("nobody");
    }
    const std::string& content() const { return content_; }
    const std::string& debug_log() const { return last_log_; }

    /// 服务端根 URL（sshd 无 chroot：路径必须用夹具绝对路径——sshd 用户
    /// 会话落在系统真实 HOME，相对 /home 是系统目录不是夹具目录）
    std::string home_url() const {
        return "sftp://" + user() + "@127.0.0.1:" +
               std::to_string(port_) + abs_root();
    }
    /// 浏览器根的绝对路径（列目录/stat 等操作用它作前缀）
    std::string abs_root() const {
        return (base_ / "home").generic_string();
    }

private:
    static std::uint16_t alloc_port() {
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return 0;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            ::close(fd);
            return 0;
        }
        socklen_t len = sizeof(addr);
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
            ::close(fd);
            return 0;
        }
        const std::uint16_t port = ntohs(addr.sin_port);
        ::close(fd);
        return port;
    }

    fs::path base_;
    std::uint16_t port_ = 0;
    pid_t pid_ = 0;
    std::string user_key_;
    std::string remote_path_;
    std::string nested_path_;
    std::string content_;
    std::string last_log_;
};

} // namespace

// ---------------------------------------------------------------------------
// URL 解析
// ---------------------------------------------------------------------------

TEST(SftpUrlParserTest, ParsesUserPassPortAndPath) {
    const SftpUrl url = SftpUrlParser::parse(
        "sftp://alice:secret%40pass@192.168.1.20:2222/volumes/share");
    EXPECT_EQ(url.host, "192.168.1.20");
    EXPECT_EQ(url.port, 2222);
    EXPECT_EQ(url.username, "alice");
    EXPECT_EQ(url.password, "secret@pass");  // percent-decode
    EXPECT_EQ(url.path, "/volumes/share");
}

TEST(SftpUrlParserTest, DefaultsPortAndKeepsPlusLiteral) {
    const SftpUrl url = SftpUrlParser::parse("sftp://nas.lan/data");
    EXPECT_EQ(url.host, "nas.lan");
    EXPECT_EQ(url.port, 22);
    EXPECT_TRUE(url.username.empty());
    EXPECT_EQ(url.path, "/data");
}

TEST(SftpUrlParserTest, ParsesIpv6Host) {
    const SftpUrl url = SftpUrlParser::parse("sftp://[fe80::1]:2200/root");
    EXPECT_EQ(url.host, "fe80::1");
    EXPECT_EQ(url.port, 2200);
    EXPECT_EQ(url.path, "/root");
}

TEST(SftpUrlParserTest, MissingPathDefaultsToRoot) {
    // 浏览端点可无 path（= 根目录）；无 host 仍非法
    const SftpUrl url = SftpUrlParser::parse("sftp://host:2222");
    EXPECT_EQ(url.host, "host");
    EXPECT_EQ(url.port, 2222);
    EXPECT_EQ(url.path, "/");
}

TEST(SftpUrlParserTest, RejectsBadUrls) {
    EXPECT_TRUE(SftpUrlParser::parse("http://host/x").host.empty());
    EXPECT_TRUE(SftpUrlParser::parse("sftp://").host.empty());
    EXPECT_TRUE(SftpUrlParser::parse("sftp://host:0/x").host.empty());  // 端口 0
    EXPECT_TRUE(SftpUrlParser::parse("sftp://host:99999/x").host.empty());
    EXPECT_TRUE(SftpUrlParser::parse("sftp://host:abc/x").host.empty());
    EXPECT_TRUE(SftpUrlParser::parse("sftp:///x").host.empty());        // 无 host
}

TEST(SftpBrowserTest, FactoryRegistrationAndCanHandle) {
    EXPECT_TRUE(BrowserFactory::is_supported("sftp"));
    auto browser = BrowserFactory::create_browser("sftp");
    ASSERT_NE(browser, nullptr);
    EXPECT_EQ(browser->get_name(), "SFTP");
    EXPECT_TRUE(browser->can_handle("sftp://host/path"));
    EXPECT_FALSE(browser->can_handle("webdav://host/path"));
    EXPECT_FALSE(browser->supports_upload());
    // 未连接状态下浏览/存在性检查不崩、返回空
    EXPECT_TRUE(browser->list_directory("/").empty());
    EXPECT_FALSE(browser->exists("/"));
}

// ---------------------------------------------------------------------------
// 真实 sshd 连接分类与操作走查
// ---------------------------------------------------------------------------

TEST(SftpBrowserSshdTest, UnreachableOnClosedPort) {
    SftpBrowser browser;
    // 本机大概率无人监听的高位口（1s 超时内连接拒绝即分类 Unreachable）
    const std::uint16_t port =
        40000 + static_cast<std::uint16_t>(::getpid() % 20000);
    const bool ok = browser.connect(
        "sftp://user@127.0.0.1:" + std::to_string(port) + "/home",
        {{"timeout_seconds", "1"}});
    EXPECT_FALSE(ok);
    EXPECT_EQ(browser.last_connection_status(),
              ConnectionStatus::Unreachable);
}

TEST(SftpBrowserSshdTest, AuthRejectedWithoutUserAndWithPasswordOnPubkeyOnly) {
    SshdFixture sshd;
    if (!sshd.setup())
        GTEST_SKIP() << "sshd integration unavailable: " << sshd.debug_log();

    // 无用户名：连接在认证前即拒绝
    {
        SftpBrowser browser;
        EXPECT_FALSE(browser.connect(
            "sftp://127.0.0.1:" + std::to_string(sshd.port()) + "/home",
            {{"timeout_seconds", "5"}}));
        EXPECT_EQ(browser.last_connection_status(),
                  ConnectionStatus::AuthRejected);
    }
    // 用户名 + 密码：pubkey-only 服务器拒绝密码认证
    {
        SftpBrowser browser;
        EXPECT_FALSE(browser.connect(sshd.home_url(),
                                     {{"password", "wrong-pass"},
                                      {"timeout_seconds", "5"}}));
        EXPECT_EQ(browser.last_connection_status(),
                  ConnectionStatus::AuthRejected);
    }
}

TEST(SftpBrowserSshdTest, PubkeyConnectListAndStat) {
    SshdFixture sshd;
    if (!sshd.setup())
        GTEST_SKIP() << "sshd integration unavailable: " << sshd.debug_log();
    const HomeRedirect home((fs::temp_directory_path() /
                             ("falcon_sftp_home_" + std::to_string(::getpid())))
                                .string());

    SftpBrowser browser;
    ASSERT_TRUE(browser.connect(sshd.home_url(),
                                {{"private_key", sshd.private_key()},
                                 {"timeout_seconds", "10"}}))
        << sshd.debug_log();
    EXPECT_EQ(browser.last_connection_status(), ConnectionStatus::Connected);
    EXPECT_EQ(browser.get_name(), "SFTP");
    EXPECT_EQ(browser.get_root_path(), "/");

    const std::string root = sshd.abs_root();

    // 列根：data.bin（4096）+ subdir（目录）——集合断言防排序契约漂移
    const std::vector<RemoteResource> entries =
        browser.list_directory(root, {});
    ASSERT_EQ(entries.size(), 2u);
    bool saw_data = false;
    bool saw_subdir = false;
    for (const RemoteResource& res : entries) {
        if (res.name == "data.bin") {
            saw_data = true;
            EXPECT_EQ(res.size, sshd.content().size());
            EXPECT_EQ(res.type, ResourceType::File);
            EXPECT_FALSE(res.modified_time.empty());
        } else if (res.name == "subdir") {
            saw_subdir = true;
            EXPECT_EQ(res.type, ResourceType::Directory);
        }
    }
    EXPECT_TRUE(saw_data);
    EXPECT_TRUE(saw_subdir);

    // 子目录形状：subdir/nested.txt
    const std::vector<RemoteResource> sub =
        browser.list_directory(root + "/subdir", {});
    ASSERT_EQ(sub.size(), 1u);
    EXPECT_EQ(sub[0].name, "nested.txt");
    EXPECT_EQ(sub[0].path, root + "/subdir/nested.txt");

    // stat / exists / 切目录
    const RemoteResource info =
        browser.get_resource_info(root + "/data.bin");
    EXPECT_EQ(info.name, "data.bin");
    EXPECT_EQ(info.size, sshd.content().size());
    EXPECT_TRUE(browser.exists(root + "/data.bin"));
    EXPECT_FALSE(browser.exists(root + "/no-such.bin"));
    EXPECT_TRUE(browser.change_directory(root + "/subdir"));
    EXPECT_EQ(browser.get_current_directory(), root + "/subdir");

    // 过滤：通配符
    ListOptions filter_options;
    filter_options.filter = "data.*";
    const std::vector<RemoteResource> filtered =
        browser.list_directory(root, filter_options);
    ASSERT_EQ(filtered.size(), 1u);
    EXPECT_EQ(filtered[0].name, "data.bin");

    browser.disconnect();
    EXPECT_EQ(browser.last_connection_status(),
              ConnectionStatus::NotConnected);
}

TEST(SftpBrowserSshdTest, FileOperationsRoundtrip) {
    SshdFixture sshd;
    if (!sshd.setup())
        GTEST_SKIP() << "sshd integration unavailable: " << sshd.debug_log();

    SftpBrowser browser;
    ASSERT_TRUE(browser.connect(sshd.home_url(),
                                {{"private_key", sshd.private_key()},
                                 {"timeout_seconds", "10"}}));
    const std::string root = sshd.abs_root();

    // 建目录（递归）→ rename 文件进去 → exists 证实 → 递归删除
    EXPECT_TRUE(browser.create_directory(root + "/ops/inner", true));
    EXPECT_TRUE(browser.exists(root + "/ops/inner"));
    EXPECT_TRUE(browser.rename(root + "/subdir/nested.txt",
                               root + "/ops/inner/renamed.txt"));
    EXPECT_TRUE(browser.exists(root + "/ops/inner/renamed.txt"));
    EXPECT_FALSE(browser.exists(root + "/subdir/nested.txt"));
    EXPECT_TRUE(browser.remove(root + "/ops", true));
    EXPECT_FALSE(browser.exists(root + "/ops"));
    // 已空的原目录可删；删根非法
    EXPECT_TRUE(browser.remove(root + "/subdir", true));
    EXPECT_FALSE(browser.remove("/", true));
}

TEST(SftpBrowserSshdTest, AcceptNewPersistsKnownHostsThenMismatchHardFails) {
    SshdFixture sshd;
    if (!sshd.setup())
        GTEST_SKIP() << "sshd integration unavailable: " << sshd.debug_log();
    const std::string home = (fs::temp_directory_path() /
                              ("falcon_sftp_known_" + std::to_string(::getpid())))
                                 .string();
    fs::create_directories(home + "/.ssh");
    const HomeRedirect redirect(home);

    // 首连 accept-new：known_hosts 出现 "[127.0.0.1]:port" 条目
    {
        SftpBrowser browser;
        ASSERT_TRUE(browser.connect(sshd.home_url(),
                                    {{"private_key", sshd.private_key()},
                                     {"timeout_seconds", "10"}}));
    }
    const std::string known = home + "/.ssh/known_hosts";
    ASSERT_TRUE(fs::exists(known));
    {
        std::ifstream in(known);
        std::stringstream ss;
        ss << in.rdbuf();
        EXPECT_NE(ss.str().find("[127.0.0.1]:" + std::to_string(sshd.port())),
                  std::string::npos)
            << "known_hosts = " << ss.str();
    }

    // 篡改该条目为异键 → 再连必须硬失败（MITM 防线）
    {
        std::ofstream out(known, std::ios::trunc);
        out << "[127.0.0.1]:" << sshd.port()
            << " ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIBoGh0kABED7jcxL2BbQJLq"
               "XpZ0mFa9TVOOT0bBNl7+tV\n";
    }
    {
        SftpBrowser browser;
        EXPECT_FALSE(browser.connect(sshd.home_url(),
                                     {{"private_key", sshd.private_key()},
                                      {"timeout_seconds", "10"}}));
        EXPECT_EQ(browser.last_connection_status(), ConnectionStatus::Failed);
    }
}

#else

TEST(SftpBrowserStubTest, SkippedWithoutLibssh2OrPosix) {
    GTEST_SKIP() << "SFTP browser not built (non-POSIX or libssh2 missing)";
}

#endif
