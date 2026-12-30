/**
 * @file nas_console_policy_test.cpp
 * @brief UI-UX-010 Qt-free OpenWrt LuCI / fnOS console contract tests
 */
#include <services/nas_console_policy.hpp>

#include <gtest/gtest.h>

using namespace falcon::desktop::nas_console_policy;

TEST(NasConsolePolicyTest, ClassifiesFromRealProtocolAndEndpoint)
{
    EXPECT_EQ(classify("OpenWrt", "http://192.168.1.1/cgi-bin/luci"),
              ConsoleKind::OpenWrtLuCI);
    EXPECT_EQ(classify("", "http://router.local/cgi-bin/luci/admin/services/falcon"),
              ConsoleKind::OpenWrtLuCI);
    EXPECT_EQ(classify("FalconDaemon", "http://nas.local:6800/jsonrpc"),
              ConsoleKind::FalconNas);
    EXPECT_EQ(classify("WebDAV", "https://dav.local/"), ConsoleKind::Unknown);
}

TEST(NasConsolePolicyTest, ElevenUciFieldsInThreeGroupsAndRiskWarnings)
{
    EXPECT_EQ(uci_fields().size(), 11u);
    EXPECT_EQ(uci_groups().size(), 3u);
    EXPECT_TRUE(validate_uci_index());

    UciConfig safe;
    EXPECT_TRUE(uci_warnings(safe).empty());

    UciConfig risky;
    risky.download_dir = "/var/downloads";
    risky.rpc_listen_host = "0.0.0.0";
    risky.rpc_port = 70000;
    risky.max_concurrent = -1;
    const auto warnings = uci_warnings(risky);
    EXPECT_EQ(warnings.size(), 4u);
    EXPECT_NE(warnings[0].find("内存盘"), std::string::npos);
    EXPECT_NE(warnings[1].find("未设置密钥"), std::string::npos);

    UciConfig with_secret = risky;
    with_secret.rpc_secret = "real-secret";
    with_secret.download_dir = "/mnt/downloads";
    EXPECT_EQ(uci_warnings(with_secret).size(), 2u);
}

TEST(NasConsolePolicyTest, FnosScreensDistinguishRealRpcFromDemo)
{
    const auto screens = fnos_screens();
    int real = 0;
    int demo = 0;
    for (const auto& screen : screens) {
        if (screen.backed_by_real_rpc) ++real;
        else ++demo;
    }
    EXPECT_EQ(real, 5);
    EXPECT_EQ(demo, 1);
    EXPECT_FALSE(all_real_rpc_screens_backed({}));
    std::vector<std::string> methods;
    for (const auto& screen : screens) {
        if (screen.name.find("Docker") != std::string::npos) continue;
        if (screen.name == "下载任务") {
            methods.insert(methods.end(), {"falcon.task.active", "falcon.task.waiting"});
        } else if (screen.name == "历史记录") {
            methods.push_back("falcon.task.stopped");
        } else if (screen.name == "文件浏览") {
            methods.insert(methods.end(),
                           {"falcon.listDir", "falcon.listStorages", "falcon.listStorageDir"});
        } else if (screen.name == "设备配对") {
            methods.insert(methods.end(),
                           {"falcon.pairStatus", "falcon.pairStart", "falcon.pairCancel",
                            "falcon.pairRemoveDevice"});
        } else {
            methods.push_back("falcon.daemon.stats");
        }
    }
    EXPECT_TRUE(all_real_rpc_screens_backed(methods));
}

TEST(NasConsolePolicyTest, ScenariosAndEndpointValidationAreHonest)
{
    EXPECT_EQ(scenario_from(false, true, 3), Scenario::Stopped);
    EXPECT_EQ(scenario_from(true, false, 3), Scenario::RpcError);
    EXPECT_EQ(scenario_from(true, true, 0), Scenario::EmptyQueue);
    EXPECT_EQ(scenario_from(true, true, 2), Scenario::Running);

    std::string normalized;
    EXPECT_TRUE(validate_console_endpoint("http://user:pass@nas.local:6800/web?x=1#frag",
                                          &normalized));
    EXPECT_EQ(normalized, "http://nas.local:6800/web");
    EXPECT_FALSE(validate_console_endpoint("ftp://nas.local/web"));
    EXPECT_FALSE(validate_console_endpoint("http://nas.local:abc/web"));
    EXPECT_FALSE(validate_console_endpoint("http:///web"));
}
