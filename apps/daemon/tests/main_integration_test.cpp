
// Integration tests for the falcon-daemon binary (src/main.cpp).
//
// Each test runs the actual executable (fork + execv) with different argument
// sets and asserts on the exit code / output. The binary is compiled with
// --coverage, so every child that terminates normally through exit()/return
// writes its .gcda data back into the build tree and contributes to coverage.
//
// NOTE: children are always stopped with SIGTERM (never SIGKILL) so that the
// normal shutdown path (and the gcov flush) runs.

#include "main_integration_test_common.hpp"

namespace {

TEST_F(MainIntegrationTest, HelpLongFlagExitsZero) {
    auto r = run_wait({"--help"});
    ASSERT_FALSE(r.timed_out);
    EXPECT_EQ(r.exit_code, 0);
    EXPECT_TRUE(contains(r.out, "Falcon Daemon")) << r.out;
    EXPECT_TRUE(contains(r.out, "--enable-rpc")) << r.out;
    EXPECT_TRUE(contains(r.out, "--rpc-listen-port")) << r.out;
}

TEST_F(MainIntegrationTest, HelpShortFlagExitsZero) {
    auto r = run_wait({"-h"});
    ASSERT_FALSE(r.timed_out);
    EXPECT_EQ(r.exit_code, 0);
    EXPECT_TRUE(contains(r.out, "Falcon Daemon")) << r.out;
}

TEST_F(MainIntegrationTest, UnknownArgumentExitsOne) {
    auto r = run_wait({"--bogus-flag"});
    ASSERT_FALSE(r.timed_out);
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.err, "Unknown argument: --bogus-flag")) << r.err;
}

TEST_F(MainIntegrationTest, TrailingOptionWithoutValueIsRejected) {
    for (const char* const arg : {"--rpc-listen-port", "--rpc-secret", "--rpc-listen-host",
                                  "--pid-file", "--working-dir", "--log-file", "--task-db"}) {
        auto r = run_wait({std::string(arg)});
        ASSERT_FALSE(r.timed_out) << arg;
        EXPECT_EQ(r.exit_code, 1) << arg;
        EXPECT_TRUE(contains(r.err, "Unknown argument")) << arg << " -> " << r.err;
    }
}

TEST_F(MainIntegrationTest, EnableRpcFalseRunsUntilSigterm) {
    auto r = run_terminate({"--enable-rpc=false"});
    ASSERT_FALSE(r.timed_out) << r.out << r.err;
    EXPECT_EQ(r.exit_code, 0);
}

TEST_F(MainIntegrationTest, EnableRpcFalsyVariantsAllRun) {
    for (const char* const v : {"0", "false", "no", "off"}) {
        auto r = run_terminate({"--enable-rpc=" + std::string(v)});
        ASSERT_FALSE(r.timed_out) << v;
        EXPECT_EQ(r.exit_code, 0) << v;
    }
}

TEST_F(MainIntegrationTest, EnableRpcTruthyVariantsReachRpcStartup) {
    // With an invalid bind address the RPC server start fails fast (exit 1),
    // which proves the flag was parsed as enabled.
    for (const char* const v : {"1", "true", "TRUE", "yes", "on", "bogus", ""}) {
        auto r = run_wait({"--enable-rpc=" + std::string(v), "--rpc-listen-host", "not-an-ip"}, 15000);
        ASSERT_FALSE(r.timed_out) << v;
        EXPECT_EQ(r.exit_code, 1) << v;
        EXPECT_TRUE(contains(r.err, "Failed to start JSON-RPC server")) << v << " -> " << r.err;
    }
}

TEST_F(MainIntegrationTest, RpcServerServesRequestsAndStopsCleanly) {
    const uint16_t port = pick_free_port();
    ASSERT_NE(port, 0);

    Proc p;
    ASSERT_TRUE(proc_start(p, {"--enable-rpc", "--rpc-listen-port", std::to_string(port),
                               "--rpc-allow-origin-all"},
                           ""));
    ASSERT_TRUE(wait_until([&] { return tcp_connect(port); }, 8000));

    const auto resp = http_post(port, make_rpc_body("system.listMethods", "[]"));
    ASSERT_TRUE(resp.has_value()) << "no RPC response";
    EXPECT_TRUE(contains(*resp, "HTTP/1.1 200")) << *resp;
    EXPECT_TRUE(contains(*resp, "Access-Control-Allow-Origin: *")) << *resp;
    const auto body = http_body(*resp);
    EXPECT_TRUE(contains(body, "falcon.task.create")) << body;
    EXPECT_TRUE(contains(body, "system.multicall")) << body;

    const auto ver = http_post(port, make_rpc_body("falcon.daemon.version", "[]"));
    ASSERT_TRUE(ver.has_value());
    EXPECT_TRUE(contains(http_body(*ver), "0.1.0")) << *ver;

    proc_signal(p, SIGTERM);
    EXPECT_TRUE(proc_finish(p, 8000));
    EXPECT_EQ(exit_code_of(p), 0);
}

TEST_F(MainIntegrationTest, RpcSecretEnforcesToken) {
    const uint16_t port = pick_free_port();
    ASSERT_NE(port, 0);

    Proc p;
    ASSERT_TRUE(proc_start(p, {"--enable-rpc", "--rpc-secret", "int-test-token",
                               "--rpc-listen-port", std::to_string(port)},
                           ""));
    ASSERT_TRUE(wait_until([&] { return tcp_connect(port); }, 8000));

    // Missing token -> unauthorized.
    auto resp = http_post(port, make_rpc_body("system.listMethods", "[]"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_TRUE(contains(http_body(*resp), "-32001")) << *resp;

    // Wrong token -> unauthorized.
    resp = http_post(port, make_rpc_body("system.listMethods", "[\"token:wrong\"]"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_TRUE(contains(http_body(*resp), "-32001")) << *resp;

    // Correct token -> success.
    resp = http_post(port, make_rpc_body("system.listMethods", "[\"token:int-test-token\"]"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_TRUE(contains(http_body(*resp), "falcon.task.create")) << *resp;

    proc_signal(p, SIGTERM);
    EXPECT_TRUE(proc_finish(p, 8000));
    EXPECT_EQ(exit_code_of(p), 0);
}

TEST_F(MainIntegrationTest, ConfFileReloadUpdatesSecretOnSighup) {
    TempDirGuard tmp(make_temp_dir());
    const std::string conf = tmp.path + "/daemon.json";
    const uint16_t port = pick_free_port();
    ASSERT_NE(port, 0);

    const auto write_conf = [&](const char* secret) {
        std::ofstream out(conf);
        out << "{\"rpc\":{\"enabled\":true,\"host\":\"127.0.0.1\","
            << "\"port\":" << port << ",\"secret\":\"" << secret << "\"}}";
    };
    write_conf("reload-old-secret");

    Proc p;
    ASSERT_TRUE(proc_start(p, {"--conf-path", conf}, ""));
    ASSERT_TRUE(wait_until([&] { return tcp_connect(port); }, 8000));

    // Old secret from the file works.
    auto resp = http_post(port, make_rpc_body("system.listMethods", "[\"token:reload-old-secret\"]"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_TRUE(contains(http_body(*resp), "falcon.task.create")) << *resp;

    // Rewrite the file with a new secret, then SIGHUP.
    write_conf("reload-new-secret");
    ASSERT_EQ(::kill(p.pid, SIGHUP), 0);
    // Main loop consumes the pending reload within ~100ms; poll for the
    // new secret to be enforced (config parse + server update take a moment).
    bool applied = false;
    for (int i = 0; i < 250 && !applied; ++i) {
        auto probe = http_post(port, make_rpc_body("system.listMethods", "[\"token:reload-new-secret\"]"));
        applied = probe.has_value() && contains(http_body(*probe), "falcon.task.create");
        if (!applied) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    EXPECT_TRUE(applied) << "new secret never became active after SIGHUP";

    // Old secret is rejected after the reload.
    resp = http_post(port, make_rpc_body("system.listMethods", "[\"token:reload-old-secret\"]"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_TRUE(contains(http_body(*resp), "-32001")) << *resp;

    proc_signal(p, SIGTERM);
    EXPECT_TRUE(proc_finish(p, 8000));
    EXPECT_EQ(exit_code_of(p), 0);
}

TEST_F(MainIntegrationTest, ConfFileReloadKeepsRunningOnBrokenFile) {
    TempDirGuard tmp(make_temp_dir());
    const std::string conf = tmp.path + "/daemon.json";
    const uint16_t port = pick_free_port();
    ASSERT_NE(port, 0);

    {
        std::ofstream out(conf);
        out << "{\"rpc\":{\"enabled\":true,\"host\":\"127.0.0.1\","
            << "\"port\":" << port << ",\"secret\":\"survivor-secret\"}}";
    }

    Proc p;
    ASSERT_TRUE(proc_start(p, {"--conf-path", conf}, ""));
    ASSERT_TRUE(wait_until([&] { return tcp_connect(port); }, 8000));

    // Break the file, then SIGHUP: reload must fail open (keep the current
    // config) instead of killing a running daemon.
    {
        std::ofstream out(conf);
        out << "{ this is not json";
    }
    ASSERT_EQ(::kill(p.pid, SIGHUP), 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    // Daemon is still alive and still authenticates with the old secret.
    auto resp = http_post(port, make_rpc_body("system.listMethods", "[\"token:survivor-secret\"]"));
    ASSERT_TRUE(resp.has_value()) << "daemon died after reloading a broken config";
    EXPECT_TRUE(contains(http_body(*resp), "falcon.task.create")) << *resp;

    proc_signal(p, SIGTERM);
    EXPECT_TRUE(proc_finish(p, 8000));
    EXPECT_EQ(exit_code_of(p), 0);
}

TEST_F(MainIntegrationTest, DownloadOptionsFromConfigAndSighupReload) {
    TempDirGuard tmp(make_temp_dir());
    const std::string conf = tmp.path + "/daemon.json";
    const uint16_t port = pick_free_port();
    ASSERT_NE(port, 0);

    const auto write_conf = [&](int max_tasks) {
        std::ofstream out(conf);
        out << "{\"rpc\":{\"enabled\":true,\"host\":\"127.0.0.1\","
            << "\"port\":" << port << ",\"secret\":\"dl-conf-token\"},"
            << "\"download\":{\"max_concurrent_tasks\":" << max_tasks << "}}";
    };
    write_conf(2);

    Proc p;
    ASSERT_TRUE(proc_start(p, {"--conf-path", conf}, ""));
    ASSERT_TRUE(wait_until([&] { return tcp_connect(port); }, 8000));

    const auto body_with = [&](const std::string& params) {
        return http_post(port, make_rpc_body("falcon.daemon.options", params));
    };

    // 配置文件的 download 节在启动时生效
    auto resp = body_with("[\"token:dl-conf-token\"]");
    ASSERT_TRUE(resp.has_value());
    EXPECT_TRUE(contains(http_body(*resp), "\"max-concurrent-downloads\":\"2\"")) << *resp;

    // 改文件 + SIGHUP：下载参数是运行时可调项，热更立即生效
    write_conf(3);
    ASSERT_EQ(::kill(p.pid, SIGHUP), 0);
    bool applied = false;
    for (int i = 0; i < 250 && !applied; ++i) {
        auto probe = body_with("[\"token:dl-conf-token\"]");
        applied = probe.has_value() &&
                  contains(http_body(*probe), "\"max-concurrent-downloads\":\"3\"");
        if (!applied) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    EXPECT_TRUE(applied) << "download option never picked up after SIGHUP";

    proc_signal(p, SIGTERM);
    EXPECT_TRUE(proc_finish(p, 8000));
    EXPECT_EQ(exit_code_of(p), 0);
}

TEST_F(MainIntegrationTest, RpcInvalidHostFailsFast) {
    auto r = run_wait({"--enable-rpc", "--rpc-listen-host", "not-an-ip"}, 15000);
    ASSERT_FALSE(r.timed_out);
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.err, "Failed to start JSON-RPC server")) << r.err;
}

TEST_F(MainIntegrationTest, DaemonModeLifecycle) {
    TempDirGuard tmp(make_temp_dir());
    const std::string pid_file = tmp.path + "/daemon.pid";
    const std::string log_file = tmp.path + "/daemon.log";

    // The exec'd process daemonizes: the direct child exits 0 immediately,
    // the daemonized grandchild keeps running in the background.
    auto r = run_wait({"--daemon",
                       "--pid-file", pid_file,
                       "--working-dir", tmp.path,
                       "--log-file", log_file,
                       "--task-db", tmp.path + "/tasks.db",
                       "--enable-rpc=false"},
                      15000);
    ASSERT_FALSE(r.timed_out) << r.out << r.err;
    EXPECT_EQ(r.exit_code, 0);

    // The daemonized grandchild must have written its pid file.
    ASSERT_TRUE(wait_until([&] { return file_exists(pid_file); }, 8000));
    std::ifstream in(pid_file);
    int daemon_pid = -1;
    in >> daemon_pid;
    ASSERT_GT(daemon_pid, 0);
    EXPECT_NE(daemon_pid, static_cast<int>(::getpid()));
    EXPECT_EQ(::kill(static_cast<pid_t>(daemon_pid), 0), 0);

    // SIGHUP triggers the reload callback, SIGTERM the graceful shutdown.
    EXPECT_EQ(::kill(static_cast<pid_t>(daemon_pid), SIGHUP), 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_EQ(::kill(static_cast<pid_t>(daemon_pid), SIGTERM), 0);

    // Normal exit removes the pid file (DaemonManager destructor).
    EXPECT_TRUE(wait_until([&] { return !file_exists(pid_file); }, 10000))
        << "daemonized process did not shut down cleanly";

    EXPECT_TRUE(file_exists(log_file));
}


// --daemon 且日志文件不可创建：redirect_stdio 的 log open 失败兜底
// （stdout/stderr 落到 /dev/null，fd==0 时跳过 close），daemon 照常运行
TEST_F(MainIntegrationTest, DaemonModeWithUnwritableLogFileStillRuns) {
    TempDirGuard tmp(make_temp_dir());
    const std::string pid_file = tmp.path + "/daemon.pid";
    // 父目录不存在 → O_CREAT 打不开 → /dev/null 兜底分支
    const std::string bad_log = tmp.path + "/no/such/dir/daemon.log";

    auto r = run_wait({"--daemon",
                       "--pid-file", pid_file,
                       "--working-dir", tmp.path,
                       "--log-file", bad_log,
                       "--task-db", tmp.path + "/tasks.db",
                       "--enable-rpc=false"},
                      15000);
    ASSERT_FALSE(r.timed_out) << r.out << r.err;
    EXPECT_EQ(r.exit_code, 0);

    // 守护化孙进程存活（stdio 已全部指向 /dev/null 也不崩）
    ASSERT_TRUE(wait_until([&] { return file_exists(pid_file); }, 8000));
    std::ifstream in(pid_file);
    int daemon_pid = -1;
    in >> daemon_pid;
    EXPECT_EQ(::kill(static_cast<pid_t>(daemon_pid), 0), 0);
    EXPECT_FALSE(file_exists(bad_log));

    EXPECT_EQ(::kill(static_cast<pid_t>(daemon_pid), SIGTERM), 0);
    EXPECT_TRUE(wait_until([&] { return !file_exists(pid_file); }, 10000))
        << "daemonized process did not shut down cleanly";
}

// ===========================================================================
// Config file (--conf-path) tests
// ===========================================================================

TEST_F(MainIntegrationTest, HelpMentionsConfPath) {
    auto r = run_wait({"--help"});
    ASSERT_FALSE(r.timed_out);
    EXPECT_EQ(r.exit_code, 0);
    EXPECT_TRUE(contains(r.out, "--conf-path")) << r.out;
    EXPECT_TRUE(contains(r.out, "--no-conf")) << r.out;
}

TEST_F(MainIntegrationTest, ConfPathMissingFileExitsOne) {
    auto r = run_wait({"--conf-path", "/falcon-does-not-exist/daemon.json"});
    ASSERT_FALSE(r.timed_out);
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.err, "cannot open config file")) << r.err;
}

TEST_F(MainIntegrationTest, ConfPathInvalidJsonExitsOne) {
    TempDirGuard tmp(make_temp_dir());
    const std::string conf = tmp.path + "/daemon.json";
    write_file(conf, "{not valid json");

    auto r = run_wait({"--conf-path", conf});
    ASSERT_FALSE(r.timed_out);
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.err, "failed to parse config file")) << r.err;
}

} // namespace
