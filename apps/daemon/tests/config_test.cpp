// daemon.json 配置文件加载测试。
// 覆盖：全量/部分键应用、缺省保持、文件与 JSON 错误、类型错误、
// 未知节/未知键告警、~ 路径展开、默认路径拼接。

#include "daemon/config.hpp"
#include "rpc/json_rpc_server.hpp"  // JsonRpcServerConfig 完整类型

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;

/// 写临时配置文件并返回路径（getpid 区分并行分片的测试进程）
std::string write_config(const std::string& content) {
    static int counter = 0;
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = static_cast<int>(::getpid());
#endif
    const std::string path = ::testing::TempDir() +
        "falcon-config-" + std::to_string(pid) + "-" +
        std::to_string(counter++) + ".json";
    std::ofstream out(path);
    out << content;
    return path;
}

struct TempFile {
    std::string path;
    explicit TempFile(std::string p) : path(std::move(p)) {}
    ~TempFile() { std::error_code ec; fs::remove(path, ec); }
};

/// 设置 home 环境变量（POSIX: HOME / Windows: USERPROFILE），返回原值
std::string set_home_env(const std::string& value) {
#ifdef _WIN32
    char buf[MAX_PATH];
    const DWORD n = GetEnvironmentVariableA("USERPROFILE", buf, MAX_PATH);
    std::string old = n > 0 ? std::string(buf, n) : std::string();
    SetEnvironmentVariableA("USERPROFILE", value.c_str());
#else
    const char* old = std::getenv("HOME");
    std::string old_str = old ? old : "";
    setenv("HOME", value.c_str(), 1);
#endif
    return old;
}

void restore_home_env(const std::string& value) {
    if (value.empty()) return;
    set_home_env(value);
}

struct AllConfigs {
    falcon::daemon::rpc::JsonRpcServerConfig rpc;
    falcon::daemon::DaemonConfig daemon;
    falcon::daemon::DownloadConfig download;
    falcon::daemon::P2spConfig p2sp;
    falcon::daemon::BrowseConfig browse;
    falcon::daemon::AccountGateConfig account;
    falcon::daemon::SearchConfig search;
    std::string task_db_path;
    bool enable_rpc = false;
    bool run_as_daemon = false;
};

falcon::daemon::ConfigLoadResult load(const std::string& path, AllConfigs& c) {
    return falcon::daemon::apply_config_file(path, c.rpc, c.daemon,
                                             c.task_db_path, c.enable_rpc,
                                             c.run_as_daemon, c.download,
                                             c.p2sp, c.browse, c.account,
                                             c.search);
}

TEST(ConfigTest, ApplyFullConfig) {
    const TempFile file(write_config(R"({
        "rpc": {
            "enabled": true,
            "host": "0.0.0.0",
            "port": 6900,
            "secret": "file-secret",
            "allow_origin_all": true
        },
        "daemon": {
            "run_as_daemon": true,
            "pid_file": "/tmp/falcon-test.pid",
            "working_dir": "/tmp",
            "log_file": "/tmp/falcon-test.log"
        },
        "storage": {
            "task_db_path": "/tmp/falcon-tasks.db"
        },
        "download": {
            "max_concurrent_tasks": 5,
            "max_overall_speed_limit": 1048576
        }
    })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.warnings.empty());

    EXPECT_TRUE(c.enable_rpc);
    EXPECT_EQ(c.rpc.bind_address, "0.0.0.0");
    EXPECT_EQ(c.rpc.listen_port, 6900);
    EXPECT_EQ(c.rpc.secret, "file-secret");
    EXPECT_TRUE(c.rpc.allow_origin_all);

    EXPECT_TRUE(c.run_as_daemon);
    EXPECT_EQ(c.daemon.pid_file, "/tmp/falcon-test.pid");
    // pid_file 显式给出即创建（与 --pid-file 一致）
    EXPECT_TRUE(c.daemon.create_pid_file);
    EXPECT_EQ(c.daemon.working_dir, "/tmp");
    EXPECT_EQ(c.daemon.log_file, "/tmp/falcon-test.log");

    EXPECT_EQ(c.task_db_path, "/tmp/falcon-tasks.db");

    ASSERT_TRUE(c.download.max_concurrent_tasks.has_value());
    EXPECT_EQ(*c.download.max_concurrent_tasks, 5u);
    ASSERT_TRUE(c.download.max_overall_speed_limit.has_value());
    EXPECT_EQ(*c.download.max_overall_speed_limit, 1048576u);
}

TEST(ConfigTest, BrowseSectionParsesStoragesAndSkipsInvalid) {
    const TempFile file(write_config(R"({
        "browse": {
            "downloads_dir": "/srv/downloads",
            "storages": [
                {
                    "name": "nasdav",
                    "type": "webdav",
                    "endpoint": "http://192.168.1.20:5005/dav",
                    "username": "admin",
                    "password": "dav-pass",
                    "timeout_seconds": 7
                },
                {
                    "name": "coldstore",
                    "type": "s3",
                    "endpoint": "http://127.0.0.1:9000",
                    "access_key": "AKIDEXAMPLE",
                    "secret_key": "s3-secret",
                    "region": "us-east-1",
                    "bucket": "falcon-e2e"
                },
                { "type": "webdav" },
                { "name": "weird", "type": "nfs" }
            ]
        }
    })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    // 缺 name/type 与非法 type 的两条各告警一次，其余干净
    ASSERT_EQ(result.warnings.size(), 2u);

    EXPECT_EQ(c.browse.downloads_dir, "/srv/downloads");
    ASSERT_EQ(c.browse.storages.size(), 2u);

    EXPECT_EQ(c.browse.storages[0].name, "nasdav");
    EXPECT_EQ(c.browse.storages[0].type, "webdav");
    EXPECT_EQ(c.browse.storages[0].endpoint, "http://192.168.1.20:5005/dav");
    EXPECT_EQ(c.browse.storages[0].username, "admin");
    EXPECT_EQ(c.browse.storages[0].password, "dav-pass");
    EXPECT_EQ(c.browse.storages[0].timeout_seconds, 7);

    EXPECT_EQ(c.browse.storages[1].name, "coldstore");
    EXPECT_EQ(c.browse.storages[1].type, "s3");
    EXPECT_EQ(c.browse.storages[1].access_key, "AKIDEXAMPLE");
    EXPECT_EQ(c.browse.storages[1].secret_key, "s3-secret");
    EXPECT_EQ(c.browse.storages[1].region, "us-east-1");
    EXPECT_EQ(c.browse.storages[1].bucket, "falcon-e2e");
    // 未给出的键保持默认
    EXPECT_EQ(c.browse.storages[1].timeout_seconds, 10);
}

TEST(ConfigTest, BrowseSectionParsesSftpEntry) {
    const TempFile file(write_config(R"({
        "browse": {
            "storages": [
                {
                    "name": "boxesftp",
                    "type": "sftp",
                    "endpoint": "sftp://192.168.1.20:2222/volumes/share",
                    "username": "admin",
                    "password": "sftp-pass",
                    "timeout_seconds": 4
                }
            ]
        }
    })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.warnings.empty());
    ASSERT_EQ(c.browse.storages.size(), 1u);
    EXPECT_EQ(c.browse.storages[0].name, "boxesftp");
    EXPECT_EQ(c.browse.storages[0].type, "sftp");
    EXPECT_EQ(c.browse.storages[0].endpoint,
              "sftp://192.168.1.20:2222/volumes/share");
    EXPECT_EQ(c.browse.storages[0].username, "admin");
    EXPECT_EQ(c.browse.storages[0].password, "sftp-pass");
    EXPECT_EQ(c.browse.storages[0].timeout_seconds, 4);
}

TEST(ConfigTest, BrowseSectionParsesSmbEntry) {
    const TempFile file(write_config(R"({
        "browse": {
            "storages": [
                {
                    "name": "boxsmb",
                    "type": "smb",
                    "endpoint": "smb://CORP;admin:pass@192.168.1.20/data",
                    "username": "admin",
                    "password": "smb-pass",
                    "region": "CORP",
                    "timeout_seconds": 4
                }
            ]
        }
    })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.warnings.empty());
    ASSERT_EQ(c.browse.storages.size(), 1u);
    EXPECT_EQ(c.browse.storages[0].name, "boxsmb");
    EXPECT_EQ(c.browse.storages[0].type, "smb");
    EXPECT_EQ(c.browse.storages[0].endpoint,
              "smb://CORP;admin:pass@192.168.1.20/data");
    EXPECT_EQ(c.browse.storages[0].username, "admin");
    EXPECT_EQ(c.browse.storages[0].password, "smb-pass");
    EXPECT_EQ(c.browse.storages[0].region, "CORP");
    EXPECT_EQ(c.browse.storages[0].timeout_seconds, 4);
}

TEST(ConfigTest, BrowseSectionAbsentKeepsDefaults) {
    const TempFile file(write_config(R"({ "rpc": { "enabled": true } })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(c.browse.downloads_dir.empty());
    EXPECT_TRUE(c.browse.storages.empty());
}

TEST(ConfigTest, BrowseStoragesNotArrayFails) {
    const TempFile file(write_config(R"({
        "browse": { "storages": "nope" }
    })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_FALSE(result.ok);
    EXPECT_NE(result.error.find("'browse.storages' must be an array"),
              std::string::npos);
}

TEST(ConfigTest, SearchSectionParsesEnabledAndEnginesPath) {
    const TempFile file(write_config(R"({
        "search": { "enabled": true, "engines_path": "/etc/falcon/engines.json" }
    })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(c.search.enabled);
    EXPECT_EQ(c.search.engines_path, "/etc/falcon/engines.json");
}

TEST(ConfigTest, SearchSectionAbsentKeepsDefaults) {
    const TempFile file(write_config(R"({ "rpc": { "enabled": true } })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_FALSE(c.search.enabled);
    EXPECT_TRUE(c.search.engines_path.empty());
}

TEST(ConfigTest, SearchSectionNotObjectFails) {
    const TempFile file(write_config(R"({ "search": 42 })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_FALSE(result.ok);
    EXPECT_NE(result.error.find("'search' section must be an object"),
              std::string::npos);
}

TEST(ConfigTest, SearchSectionEnabledTypeMismatchFails) {
    const TempFile file(write_config(R"({
        "search": { "enabled": "yes" }
    })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_FALSE(result.ok);
}

TEST(ConfigTest, SearchSectionUnknownKeyWarns) {
    const TempFile file(write_config(R"({
        "search": { "enabled": true, "bogus": 1 }
    })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(c.search.enabled);
    bool warned = false;
    for (const auto& w : result.warnings)
        if (w.find("bogus") != std::string::npos) warned = true;
    EXPECT_TRUE(warned);
}

TEST(ConfigTest, DownloadSectionOptionalSemantics) {
    const TempFile file(write_config(R"({
        "download": { "max_concurrent_tasks": 3 }
    })"));

    AllConfigs c;
    // 预置另一个键已有值：文件未出现的键必须保持原样（不动引擎默认）
    c.download.max_overall_speed_limit = 42u;

    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    ASSERT_TRUE(c.download.max_concurrent_tasks.has_value());
    EXPECT_EQ(*c.download.max_concurrent_tasks, 3u);
    ASSERT_TRUE(c.download.max_overall_speed_limit.has_value());
    EXPECT_EQ(*c.download.max_overall_speed_limit, 42u);
}

TEST(ConfigTest, DownloadSectionAbsentKeepsNullopt) {
    const TempFile file(write_config(R"({ "rpc": { "port": 6802 } })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_FALSE(c.download.max_concurrent_tasks.has_value());
    EXPECT_FALSE(c.download.max_overall_speed_limit.has_value());
}

TEST(ConfigTest, DownloadSectionTypeMismatchFails) {
    const TempFile file(write_config(R"({
        "download": { "max_concurrent_tasks": "three" }
    })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'max_concurrent_tasks'"),
              std::string::npos);
}

TEST(ConfigTest, P2spShareEnabledTypeMismatchFails) {
    const TempFile file(write_config(R"({ "p2sp": { "share": { "enabled": "yes" } } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'enabled'"),
              std::string::npos);
}

TEST(ConfigTest, P2spShareOneWayTypeMismatchFails) {
    const TempFile file(write_config(R"({ "p2sp": { "share": { "one_way": 1 } } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'one_way'"),
              std::string::npos);
}

TEST(ConfigTest, P2spShareHashDelayTypeMismatchFails) {
    const TempFile file(write_config(R"({ "p2sp": { "share": { "hash_delay_s": "1" } } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'hash_delay_s'"),
              std::string::npos);
}

TEST(ConfigTest, P2spShareAnnounceMirrorsTypeMismatchFails) {
    const TempFile file(write_config(R"({ "p2sp": { "share": { "announce_mirrors": 1 } } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'announce_mirrors'"),
              std::string::npos);
}

TEST(ConfigTest, P2spRendezvousHostTypeMismatchFails) {
    const TempFile file(write_config(R"({ "p2sp": { "rendezvous": { "host": 123 } } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'host'"),
              std::string::npos);
}

TEST(ConfigTest, P2spRendezvousServerTokenTypeMismatchFails) {
    const TempFile file(write_config(R"({ "p2sp": { "rendezvous": { "server_token": 5 } } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'server_token'"),
              std::string::npos);
}

TEST(ConfigTest, P2spRendezvousGroupTokenTypeMismatchFails) {
    const TempFile file(write_config(R"({ "p2sp": { "rendezvous": { "group_token": true } } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'group_token'"),
              std::string::npos);
}

TEST(ConfigTest, P2spRendezvousAdvertiseAddrTypeMismatchFails) {
    const TempFile file(write_config(R"({ "p2sp": { "rendezvous": { "advertise_addr": 9 } } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'advertise_addr'"),
              std::string::npos);
}

TEST(ConfigTest, P2spRendezvousAdvertiseDirectTypeMismatchFails) {
    const TempFile file(write_config(R"({ "p2sp": { "rendezvous": { "advertise_direct": "true" } } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'advertise_direct'"),
              std::string::npos);
}

TEST(ConfigTest, PartialConfigKeepsValues) {
    const TempFile file(write_config(R"({
        "rpc": { "port": 7001 }
    })"));

    AllConfigs c;
    c.rpc.listen_port = 12345;  // 模拟"已设置"的状态
    c.rpc.secret = "keep-me";
    c.daemon.pid_file = "/keep/me.pid";
    c.task_db_path = "/keep/tasks.db";

    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(c.rpc.listen_port, 7001);  // 文件中出现的键覆盖
    EXPECT_EQ(c.rpc.secret, "keep-me");  // 未出现的键保持
    EXPECT_FALSE(c.enable_rpc);
    EXPECT_EQ(c.daemon.pid_file, "/keep/me.pid");
    EXPECT_EQ(c.task_db_path, "/keep/tasks.db");
}

TEST(ConfigTest, MissingFileFails) {
    AllConfigs c;
    const auto result =
        load(::testing::TempDir() + "falcon-config-does-not-exist.json", c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("cannot open"), std::string::npos);
}

TEST(ConfigTest, InvalidJsonFails) {
    const TempFile file(write_config("{not valid json"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("failed to parse"), std::string::npos);
}

TEST(ConfigTest, RootNotObjectFails) {
    const TempFile file(write_config("[1, 2, 3]"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("root must be a JSON object"), std::string::npos);
}

TEST(ConfigTest, SectionNotObjectFails) {
    const TempFile file(write_config(R"({ "rpc": 5 })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("'rpc' section must be an object"),
              std::string::npos);
}

TEST(ConfigTest, TypeMismatchFails) {
    const TempFile file(write_config(R"({ "rpc": { "port": "not-a-number" } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'port'"),
              std::string::npos);
}

TEST(ConfigTest, UnknownSectionAndKeysWarn) {
    const TempFile file(write_config(R"({
        "unknown_section": {},
        "rpc": { "port": 6801, "prot": 123 },
        "storage": { "task_db_pat": "/x" }
    })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    // 节级告警先收集（root 遍历），键级告警随后按节处理顺序出现
    ASSERT_EQ(result.warnings.size(), 3u);
    EXPECT_NE(result.warnings[0].find("unknown config section: unknown_section"),
              std::string::npos);
    EXPECT_NE(result.warnings[1].find("unknown key in 'rpc' section: prot"),
              std::string::npos) << result.warnings[1];
    EXPECT_NE(result.warnings[2].find("unknown key in 'storage' section: task_db_pat"),
              std::string::npos) << result.warnings[2];
}

TEST(ConfigTest, ExpandHomePath) {
    const std::string old_home = set_home_env("/home/falcon-user");
    const auto expanded = falcon::daemon::expand_home_path("~/downloads");
    restore_home_env(old_home);
    EXPECT_EQ(expanded, "/home/falcon-user/downloads");
}

TEST(ConfigTest, ExpandHomePathWithoutPrefix) {
    EXPECT_EQ(falcon::daemon::expand_home_path("/var/lib/falcon"),
              "/var/lib/falcon");
    EXPECT_EQ(falcon::daemon::expand_home_path("relative/path"),
              "relative/path");
}

TEST(ConfigTest, TaskDbPathExpanded) {
    const std::string old_home = set_home_env("/home/falcon-user");
    const TempFile file(
        write_config(R"({ "storage": { "task_db_path": "~/tasks.db" } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    restore_home_env(old_home);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(c.task_db_path, "/home/falcon-user/tasks.db");
}

TEST(ConfigTest, DefaultConfigFileUnderConfigDir) {
    const auto path = falcon::daemon::get_default_config_file();
    EXPECT_EQ(path, falcon::daemon::get_default_config_dir() + "/daemon.json");
}

//==============================================================================
// 批次 S：非 rpc 节的「节非 object」与各节键类型错误
//（此前只测过 rpc 节的这两种失败形态）
//==============================================================================

TEST(ConfigTest, DaemonSectionNotObjectFails) {
    const TempFile file(write_config(R"({ "daemon": 5 })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("'daemon' section must be an object"),
              std::string::npos);
}

TEST(ConfigTest, StorageSectionNotObjectFails) {
    const TempFile file(write_config(R"({ "storage": "x" })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("'storage' section must be an object"),
              std::string::npos);
}

TEST(ConfigTest, DownloadSectionNotObjectFails) {
    const TempFile file(write_config(R"({ "download": [] })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("'download' section must be an object"),
              std::string::npos);
}

TEST(ConfigTest, RpcAllowOriginAllTypeMismatchFails) {
    const TempFile file(write_config(R"({ "rpc": { "allow_origin_all": "yes" } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'allow_origin_all'"),
              std::string::npos);
}

TEST(ConfigTest, DaemonPidFileTypeMismatchFails) {
    const TempFile file(write_config(R"({ "daemon": { "pid_file": 123 } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'pid_file'"),
              std::string::npos);
}

TEST(ConfigTest, DaemonWorkingDirTypeMismatchFails) {
    const TempFile file(write_config(R"({ "daemon": { "working_dir": true } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'working_dir'"),
              std::string::npos);
}

TEST(ConfigTest, DaemonLogFileTypeMismatchFails) {
    const TempFile file(write_config(R"({ "daemon": { "log_file": [] } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'log_file'"),
              std::string::npos);
}

TEST(ConfigTest, StorageTaskDbTypeMismatchFails) {
    const TempFile file(write_config(R"({ "storage": { "task_db_path": 42 } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'task_db_path'"),
              std::string::npos);
}

TEST(ConfigTest, DownloadSpeedLimitTypeMismatchFails) {
    const TempFile file(
        write_config(R"({ "download": { "max_overall_speed_limit": "fast" } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'max_overall_speed_limit'"),
              std::string::npos);
}

// 批次 Y：HOME 未设置时默认配置目录回落 /etc/falcon（而非崩溃或空串）
// MCP 端点配置（daemon.json "mcp" 节）
TEST(ConfigTest, McpSectionEnabledParses) {
    const TempFile file(
        write_config(R"({ "mcp": { "enabled": true } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.warnings.empty());
    EXPECT_TRUE(c.rpc.mcp_enabled);
}

TEST(ConfigTest, McpSectionUnknownKeyWarns) {
    const TempFile file(write_config(
        R"({ "mcp": { "enabled": true, "port": 1234 } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    ASSERT_EQ(result.warnings.size(), 1u);
    EXPECT_NE(result.warnings[0].find("unknown key in 'mcp' section: port"),
              std::string::npos)
        << result.warnings[0];
    EXPECT_TRUE(c.rpc.mcp_enabled);
}

TEST(ConfigTest, McpEnabledTypeMismatchFails) {
    const TempFile file(
        write_config(R"({ "mcp": { "enabled": "yes" } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'enabled'"),
              std::string::npos);
}

TEST(ConfigTest, DefaultConfigDirFallsBackWithoutHome) {
#ifdef _WIN32
    GTEST_SKIP() << "POSIX-only: unsetenv HOME 分支";
#else
    const char* old = ::getenv("HOME");
    const std::string old_str = old ? old : "";
    ::unsetenv("HOME");
    const auto dir = falcon::daemon::get_default_config_dir();
    if (!old_str.empty()) ::setenv("HOME", old_str.c_str(), 1);
    EXPECT_EQ(dir, "/etc/falcon");
#endif
}

//==============================================================================
// P2SP 共享与 Rendezvous 接入（daemon.json "p2sp" 节，§16.5）
//==============================================================================

TEST(ConfigTest, P2spSectionAbsentKeepsSharingOff) {
    const TempFile file(write_config(R"({ "rpc": { "port": 6802 } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    // 默认整体缺省 = 共享关闭（行为零变化）
    EXPECT_FALSE(c.p2sp.share.enabled);
    EXPECT_EQ(c.p2sp.share.mode, "standard");
    EXPECT_FALSE(c.p2sp.share.one_way);
    EXPECT_EQ(c.p2sp.share.ttl_s, 86400u);
    EXPECT_EQ(c.p2sp.share.hash_delay_s, 0u);
    EXPECT_TRUE(c.p2sp.share.announce_mirrors);
    EXPECT_EQ(c.p2sp.rendezvous.host, "127.0.0.1");
    EXPECT_EQ(c.p2sp.rendezvous.port, 7800);
    EXPECT_TRUE(c.p2sp.rendezvous.advertise_direct);
}

TEST(ConfigTest, P2spSectionFullRoundTrip) {
    const TempFile file(write_config(R"({
        "p2sp": {
            "share": {
                "enabled": true,
                "mode": "hash_only",
                "one_way": true,
                "ttl_s": 259200,
                "hash_delay_s": 30,
                "announce_mirrors": false
            },
            "rendezvous": {
                "host": "192.168.1.10",
                "port": 7900,
                "server_token": "srv-token",
                "group_token": "grp-token",
                "advertise_addr": "10.0.0.5:7777",
                "advertise_direct": false
            }
        }
    })"));

    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.warnings.empty());

    EXPECT_TRUE(c.p2sp.share.enabled);
    EXPECT_EQ(c.p2sp.share.mode, "hash_only");
    EXPECT_TRUE(c.p2sp.share.one_way);
    EXPECT_EQ(c.p2sp.share.ttl_s, 259200u);
    EXPECT_EQ(c.p2sp.share.hash_delay_s, 30u);
    EXPECT_FALSE(c.p2sp.share.announce_mirrors);

    EXPECT_EQ(c.p2sp.rendezvous.host, "192.168.1.10");
    EXPECT_EQ(c.p2sp.rendezvous.port, 7900);
    EXPECT_EQ(c.p2sp.rendezvous.server_token, "srv-token");
    EXPECT_EQ(c.p2sp.rendezvous.group_token, "grp-token");
    EXPECT_EQ(c.p2sp.rendezvous.advertise_addr, "10.0.0.5:7777");
    EXPECT_FALSE(c.p2sp.rendezvous.advertise_direct);
}

TEST(ConfigTest, P2spShareModeInvalidWarnsAndKeepsStandard) {
    const TempFile file(write_config(
        R"({ "p2sp": { "share": { "enabled": true, "mode": "stealth" } } })"));
    AllConfigs c;
    // 预置现值：非法值告警保留 standard（拼错模式名不静默失效，
    // 也不至于让守护进程起不来）
    c.p2sp.share.mode = "hash_only";

    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    ASSERT_EQ(result.warnings.size(), 1u);
    EXPECT_NE(result.warnings[0].find("p2sp.share.mode"), std::string::npos)
        << result.warnings[0];
    EXPECT_EQ(c.p2sp.share.mode, "hash_only");
}

TEST(ConfigTest, P2spShareTypeMismatchFails) {
    const TempFile file(
        write_config(R"({ "p2sp": { "share": { "ttl_s": "one-day" } } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'ttl_s'"),
              std::string::npos);
}

TEST(ConfigTest, P2spRendezvousTypeMismatchFails) {
    const TempFile file(
        write_config(R"({ "p2sp": { "rendezvous": { "port": "not-a-port" } } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("invalid type for key 'port'"),
              std::string::npos);
}

TEST(ConfigTest, P2spSectionNotObjectFails) {
    const TempFile file(write_config(R"({ "p2sp": 5 })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("'p2sp' section must be an object"),
              std::string::npos);
}

TEST(ConfigTest, P2spShareSectionNotObjectFails) {
    const TempFile file(write_config(R"({ "p2sp": { "share": "x" } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("'p2sp.share' section must be an object"),
              std::string::npos);
}

TEST(ConfigTest, P2spRendezvousSectionNotObjectFails) {
    const TempFile file(write_config(R"({ "p2sp": { "rendezvous": [] } })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("'p2sp.rendezvous' section must be an object"),
              std::string::npos);
}

TEST(ConfigTest, P2spUnknownKeysWarn) {
    const TempFile file(write_config(R"({
        "p2sp": {
            "share": { "enabled": true, "shar": true },
            "rendezvous": { "host": "h", "post": 1 }
        }
    })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    ASSERT_EQ(result.warnings.size(), 2u);
    EXPECT_NE(result.warnings[0].find("unknown key in 'p2sp.share' section: shar"),
              std::string::npos) << result.warnings[0];
    EXPECT_NE(result.warnings[1].find("unknown key in 'p2sp.rendezvous' section: post"),
              std::string::npos) << result.warnings[1];
    // 已知键照常生效
    EXPECT_TRUE(c.p2sp.share.enabled);
    EXPECT_EQ(c.p2sp.rendezvous.host, "h");
}

TEST(ConfigTest, AccountGateSectionParses) {
    const TempFile file(write_config(R"({
        "account": {
            "url": "http://127.0.0.1:8340",
            "service_token": "svc-token",
            "timeout_ms": 1500
        }
    })"));
    AllConfigs c;
    const auto result = load(file.path, c);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(c.account.url, "http://127.0.0.1:8340");
    EXPECT_EQ(c.account.service_token, "svc-token");
    EXPECT_EQ(c.account.timeout_ms, 1500);
}

TEST(ConfigTest, AccountGateDefaultsAndErrors) {
    {
        AllConfigs c;
        const TempFile file(write_config("{}"));
        const auto result = load(file.path, c);
        ASSERT_TRUE(result.ok) << result.error;
        EXPECT_TRUE(c.account.url.empty());
        EXPECT_TRUE(c.account.service_token.empty());
        EXPECT_EQ(c.account.timeout_ms, 3000);
    }
    struct BadCase {
        const char* name;
        const char* json;
    };
    const BadCase cases[] = {
        {"section-not-object", R"({"account": 42})"},
        {"timeout-range", R"({"account": {"timeout_ms": 5}})"},
        {"timeout-type", R"({"account": {"timeout_ms": "fast"}})"},
        {"url-type", R"({"account": {"url": 1}})"},
    };
    for (const auto& bad : cases) {
        const TempFile file(write_config(bad.json));
        AllConfigs c;
        const auto result = load(file.path, c);
        EXPECT_FALSE(result.ok) << bad.name;
    }
}

} // namespace
