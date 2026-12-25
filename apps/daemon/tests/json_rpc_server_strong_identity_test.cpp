// ============================================================================
// 强设备身份门（todo ACC-SRV-006）：能力门 + 验签器同时设岗后，
// X-Falcon-Device 自报值不再可信——只有验签器认下的设备指纹放行，
// 授权表按指纹查；缺头 / 旧自报值 / 验签失败同形 -32002，能力面外
// 方法不付验签调用。验签器口径的真身（accountd DeviceClaimVerifier）
// 由 falcon_accountd_tests 覆盖，这里验 server 接线与拒绝顺序。
// ============================================================================

#include "json_rpc_server_coverage_test_common.hpp"
#include "rpc/connects_permission_store.hpp"

#include <falcon/protocols/net/device_permission.hpp>

#include <map>

namespace {

using falcon::daemon::rpc::JsonRpcServer;

constexpr const char* kBoundFingerprint = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

struct StrongIdentityRig {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::ConnectsPermissionStore store;
    std::unique_ptr<JsonRpcServer> server;
    std::map<std::string, std::string> verified;  // claim 头值 → 指纹
    int verify_calls = 0;

    StrongIdentityRig(const std::string& grant_fingerprint,
                      bool grant_nas = true)
    {
        engine.register_handler(std::make_unique<StubHandler>());
        falcon::daemon::rpc::JsonRpcServerConfig cfg;
        cfg.listen_port = 0;
        cfg.secret.clear();
        cfg.bind_address = "127.0.0.1";
        server = std::make_unique<JsonRpcServer>(&engine, cfg);
        server->set_capability_gate(
            [this](const std::string& peer, falcon::net::DeviceCapability cap) {
                return store.check(peer, cap);
            });
        server->set_strong_identity_verifier(
            [this](const std::string& header) -> std::string {
                ++verify_calls;
                const auto it = verified.find(header);
                return it == verified.end() ? std::string{} : it->second;
            });
        if (grant_nas) {
            store.grant(grant_fingerprint,
                        falcon::net::DeviceCapability::kNasTaskManage,
                        "test-admin");
        }
    }

    static json add_req()
    {
        return {{"jsonrpc", "2.0"},
                {"id", 1},
                {"method", "falcon.task.create"},
                {"params", json::array({json::array({"test://strong/x"}),
                                  json{{"dir", falcon_test_temp_dir()}}})}};
    }

    json call_with_header(const json& req, const std::string& device_header)
    {
        std::string http = make_http_post(req.dump());
        if (!device_header.empty()) {
            http.replace(http.find("\r\n\r\n"), 0,
                         "\r\nX-Falcon-Device: " + device_header);
        }
        auto full = raw_request(server->port(), http);
        EXPECT_TRUE(full.has_value());
        if (!full.has_value()) return json();
        auto body = extract_body(*full);
        EXPECT_TRUE(body.has_value());
        if (!body.has_value()) return json();
        return json::parse(*body);
    }
};

/// 验签通过的指纹放行：授权表按指纹而非声明里的自报 id 查
TEST(JsonRpcStrongIdentityTest, VerifiedFingerprintIsGranted)
{
    StrongIdentityRig rig(kBoundFingerprint);
    ASSERT_TRUE(rig.server->start());
    rig.verified["claim.abc.sig"] = kBoundFingerprint;

    json resp = rig.call_with_header(StrongIdentityRig::add_req(), "claim.abc.sig");
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_FALSE(resp["result"].get<std::string>().empty());
    EXPECT_EQ(rig.verify_calls, 1);
}

/// 旧自报值（即便等于授权表里的键）不再生效；验签失败同形拒绝；
/// 拒绝先于分发触达（引擎零任务）
TEST(JsonRpcStrongIdentityTest, SelfReportNoLongerGrants)
{
    StrongIdentityRig rig(kBoundFingerprint);
    ASSERT_TRUE(rig.server->start());

    // 自报值字面就是已授权指纹——强身份门下必须经验签，未登记 → 拒
    json legacy = rig.call_with_header(StrongIdentityRig::add_req(),
                                       kBoundFingerprint);
    ASSERT_TRUE(legacy.contains("error")) << legacy.dump();
    EXPECT_EQ(legacy["error"]["code"], -32002);
    EXPECT_EQ(rig.verify_calls, 1);

    // 验签器认下的指纹未获授权 → 拒
    rig.verified["claim.other.sig"] = "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";
    json foreign = rig.call_with_header(StrongIdentityRig::add_req(),
                                        "claim.other.sig");
    ASSERT_TRUE(foreign.contains("error")) << foreign.dump();
    EXPECT_EQ(foreign["error"]["code"], -32002);

    EXPECT_TRUE(rig.engine.get_all_tasks().empty());
}

/// 缺头不调验签器（无凭据可验）；能力面外方法不调验签器
TEST(JsonRpcStrongIdentityTest, MissingHeaderAndNonGatedMethodsSkipVerify)
{
    StrongIdentityRig rig(kBoundFingerprint);
    ASSERT_TRUE(rig.server->start());

    json no_hdr = rig.call_with_header(StrongIdentityRig::add_req(), "");
    ASSERT_TRUE(no_hdr.contains("error")) << no_hdr.dump();
    EXPECT_EQ(no_hdr["error"]["code"], -32002);
    EXPECT_EQ(rig.verify_calls, 0);

    json stat = {{"jsonrpc", "2.0"}, {"id", 2},
                 {"method", "falcon.daemon.stats"},
                 {"params", json::array()}};
    json stat_resp = rig.call_with_header(stat, "claim.abc.sig");
    ASSERT_TRUE(stat_resp.contains("result")) << stat_resp.dump();
    EXPECT_EQ(rig.verify_calls, 0);
}

/// 能力门未设时强身份门不介入（未授权面不付网络验签开销）
TEST(JsonRpcStrongIdentityTest, VerifierInertWithoutCapabilityGate)
{
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<StubHandler>());
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.bind_address = "127.0.0.1";
    JsonRpcServer server(&engine, cfg);
    int calls = 0;
    server.set_strong_identity_verifier(
        [&calls](const std::string&) -> std::string {
            ++calls;
            return {};
        });
    ASSERT_TRUE(server.start());

    std::string http = make_http_post(StrongIdentityRig::add_req().dump());
    http.replace(http.find("\r\n\r\n"), 0,
                 "\r\nX-Falcon-Device: claim.abc.sig");
    auto full = raw_request(server.port(), http);
    ASSERT_TRUE(full.has_value());
    auto body = extract_body(*full);
    ASSERT_TRUE(body.has_value());
    json resp = json::parse(*body);
    EXPECT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(calls, 0);
    server.stop();
}

} // namespace
