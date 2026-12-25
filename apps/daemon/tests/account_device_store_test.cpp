// ============================================================================
// 本机已绑定设备表（todo ACC-SRV-006 收尾）：falcon.accountBind /
// accountUnbind / accountDevices 只认签名声明验出的 daemon id（验签器
// 这里以映射表注入；真验签链见 falcon_accountd_tests）；能力面在设备表
// 非空时按本表放行——验签通过但未登记 → -32002，登记后放行，解绑后
// 立即拒绝；表落盘重启可恢复。验签器未设 → 三方法 -32002。
// 设备表一旦接上：强验签身份须在表内（授权表内有授权也不放行）。
// ============================================================================

#include "json_rpc_server_coverage_test_common.hpp"
#include "rpc/connects_permission_store.hpp"

#include "rpc/account_device_store.hpp"

#include <filesystem>
#include <fstream>
#include <map>
#include <string>

namespace {

using falcon::daemon::rpc::AccountDeviceStore;
using falcon::daemon::rpc::JsonRpcServer;

constexpr const char* kDeviceA =
    "0123456789abcdef0123456789abcdef00000000000000000000000000000000";
constexpr const char* kDeviceB =
    "fedcba9876543210fedcba9876543210ffffffffffffffffffffffffffffffff";

std::filesystem::path temp_store_path(const std::string& tag)
{
    const auto path = std::filesystem::temp_directory_path() /
                      ("falcon-acc006-" + tag + "-" +
                       std::to_string(::testing::UnitTest::GetInstance()
                                          ->current_test_info()
                                          ->line()) +
                       ".json");
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return path;
}

struct AccountLedgerRig {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::ConnectsPermissionStore store;
    AccountDeviceStore ledger;
    std::unique_ptr<JsonRpcServer> server;
    std::map<std::string, std::string> verified;  // claim 头值 → daemon id
    int verify_calls = 0;

    explicit AccountLedgerRig(const std::filesystem::path& path)
        : ledger(path.string())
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
        server->set_account_device_store(&ledger);
    }

    json call(const std::string& method, const std::string& claim,
              json params = json::array())
    {
        const json req = {{"jsonrpc", "2.0"},
                          {"id", 1},
                          {"method", method},
                          {"params", std::move(params)}};
        std::string http = make_http_post(req.dump());
        if (!claim.empty()) {
            http.replace(http.find("\r\n\r\n"), 0,
                         "\r\nX-Falcon-Device: " + claim);
        }
        auto full = raw_request(server->port(), http);
        EXPECT_TRUE(full.has_value());
        if (!full.has_value()) return json();
        auto body = extract_body(*full);
        EXPECT_TRUE(body.has_value());
        if (!body.has_value()) return json();
        return json::parse(*body);
    }

    json add_task(const std::string& claim)
    {
        return call("falcon.task.create", claim,
                    json::array({json::array({"test://acc006/x"}),
                                  json{{"dir", falcon_test_temp_dir()}}}));
    }
};

TEST(AccountDeviceStoreTest, BindPersistsAndReloads)
{
    const auto path = temp_store_path("persist");
    {
        AccountDeviceStore store(path.string());
        EXPECT_FALSE(store.contains(kDeviceA));
        const auto first = store.bind(kDeviceA, "laptop", "u-1");
        EXPECT_EQ(first.daemon_id, kDeviceA);
        EXPECT_EQ(first.name, "laptop");
        EXPECT_TRUE(store.contains(kDeviceA));
        // 幂等重绑：保留首次绑定时刻，按非空字段刷新
        store.bind(kDeviceA, "", "");
        const auto again = store.bind(kDeviceA, "renamed", "u-2");
        EXPECT_EQ(again.bound_at, first.bound_at);
        EXPECT_EQ(again.name, "renamed");
        EXPECT_EQ(again.user_falcon_id, "u-2");
        EXPECT_EQ(store.devices().size(), 1U);
        // 非法 id 不入表
        store.bind("not-a-daemon-id", "x", "");
        EXPECT_EQ(store.devices().size(), 1U);
    }
    {
        AccountDeviceStore reloaded(path.string());
        ASSERT_TRUE(reloaded.contains(kDeviceA));
        ASSERT_EQ(reloaded.devices().size(), 1U);
        EXPECT_EQ(reloaded.devices()[0].name, "renamed");
        EXPECT_TRUE(reloaded.unbind(kDeviceA));
        EXPECT_FALSE(reloaded.unbind(kDeviceA));
        EXPECT_FALSE(reloaded.contains(kDeviceA));
    }
    {
        AccountDeviceStore empty(path.string());
        EXPECT_TRUE(empty.devices().empty());
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST(AccountDeviceStoreTest, CorruptFileReadsAsEmpty)
{
    const auto path = temp_store_path("corrupt");
    {
        std::ofstream out(path);
        out << "{\"devices\": [";
    }
    AccountDeviceStore store(path.string());
    EXPECT_TRUE(store.devices().empty());
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

/// 设备表非空 = 本机设备表模式：验签通过但未登记拒绝，登记后放行，
/// 解绑后立即拒绝；验签失败/缺头同形拒绝
TEST(AccountDeviceStoreTest, LedgerGatesCapabilitySurface)
{
    const auto path = temp_store_path("gate");
    AccountLedgerRig rig(path);
    ASSERT_EQ(rig.ledger.bind(kDeviceA, "a", "").daemon_id, kDeviceA);
    rig.store.grant(kDeviceA, falcon::net::DeviceCapability::kNasTaskManage,
                    "admin");
    rig.store.grant(kDeviceB, falcon::net::DeviceCapability::kNasTaskManage,
                    "admin");
    ASSERT_TRUE(rig.server->start());
    rig.verified["claim.a"] = kDeviceA;
    rig.verified["claim.b"] = kDeviceB;

    // 未登记设备：验签通过、授权表也有授权，照样拒
    json denied = rig.add_task("claim.b");
    ASSERT_TRUE(denied.contains("error")) << denied.dump();
    EXPECT_EQ(denied["error"]["code"], -32002);

    // 缺头 / 验签失败：拒
    json no_hdr = rig.add_task("");
    ASSERT_TRUE(no_hdr.contains("error"));
    EXPECT_EQ(no_hdr["error"]["code"], -32002);
    json forged = rig.add_task("claim.forged");
    ASSERT_TRUE(forged.contains("error"));
    EXPECT_EQ(forged["error"]["code"], -32002);

    // 已登记设备：放行（授权表为空不拦）
    json allowed = rig.add_task("claim.a");
    ASSERT_TRUE(allowed.contains("result")) << allowed.dump();
    EXPECT_FALSE(allowed["result"].get<std::string>().empty());

    // 远端设备自行登记后放行（NAS 设备面板语义）
    json bind_b = rig.call("falcon.accountBind", "claim.b",
                           json::array({json{{"name", "phone"}}}));
    ASSERT_TRUE(bind_b.contains("result")) << bind_b.dump();
    EXPECT_TRUE(bind_b["result"]["bound"].get<bool>());
    EXPECT_EQ(bind_b["result"]["daemon_id"], kDeviceB);
    EXPECT_EQ(bind_b["result"]["name"], "phone");
    json b_task = rig.add_task("claim.b");
    ASSERT_TRUE(b_task.contains("result")) << b_task.dump();

    // 列表：两台，self 按调用方标
    json list = rig.call("falcon.accountDevices", "claim.a");
    ASSERT_TRUE(list.contains("result")) << list.dump();
    ASSERT_EQ(list["result"]["devices"].size(), 2U);
    for (const auto& d : list["result"]["devices"]) {
        EXPECT_EQ(d["self"].get<bool>(), d["daemon_id"] == kDeviceA);
    }

    // 解绑：立即拒绝
    json unbind = rig.call("falcon.accountUnbind", "claim.b");
    ASSERT_TRUE(unbind.contains("result")) << unbind.dump();
    EXPECT_TRUE(unbind["result"]["unbound"].get<bool>());
    json after = rig.add_task("claim.b");
    ASSERT_TRUE(after.contains("error")) << after.dump();
    EXPECT_EQ(after["error"]["code"], -32002);

    // 设备表控权（即便授权表里有该指纹的授权）：清空后一律拒
    json unbind_a = rig.call("falcon.accountUnbind", "claim.a");
    ASSERT_TRUE(unbind_a.contains("result"));
    EXPECT_TRUE(rig.ledger.devices().empty());
    json back = rig.add_task("claim.a");
    ASSERT_TRUE(back.contains("error")) << back.dump();
    EXPECT_EQ(back["error"]["code"], -32002);

    // 重新登记后放行
    json rebind = rig.call("falcon.accountBind", "claim.a");
    ASSERT_TRUE(rebind.contains("result")) << rebind.dump();
    json again_ok = rig.add_task("claim.a");
    ASSERT_TRUE(again_ok.contains("result")) << again_ok.dump();

    std::error_code ec;
    std::filesystem::remove(path, ec);
}

/// 账号设备表面只认验签器判定的身份
TEST(AccountDeviceStoreTest, AccountMethodsRefuseUnverified)
{
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<StubHandler>());
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret.clear();
    cfg.bind_address = "127.0.0.1";
    JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    auto post = [&server](const json& req) {
        auto full = raw_request(server.port(), make_http_post(req.dump()));
        EXPECT_TRUE(full.has_value());
        auto body = full ? extract_body(*full) : std::nullopt;
        EXPECT_TRUE(body.has_value());
        return body ? json::parse(*body) : json();
    };
    auto call = [&](const std::string& method) {
        return post({{"jsonrpc", "2.0"}, {"id", 1}, {"method", method},
                     {"params", json::array()}});
    };

    // 未设验签器：即便带自报头也拒
    std::string http = make_http_post(
        json{{"jsonrpc", "2.0"}, {"id", 1},
             {"method", "falcon.accountBind"},
             {"params", json::array()}}
            .dump());
    http.replace(http.find("\r\n\r\n"), 0, std::string("\r\nX-Falcon-Device: ") + kDeviceA);
    auto full = raw_request(server.port(), http);
    ASSERT_TRUE(full.has_value());
    auto body = extract_body(*full);
    ASSERT_TRUE(body.has_value());
    json resp = json::parse(*body);
    ASSERT_TRUE(resp.contains("error")) << resp.dump();
    EXPECT_EQ(resp["error"]["code"], -32002);

    // 设岗但未接设备表：三方法一律拒（不静默吞掉）
    server.set_strong_identity_verifier(
        [](const std::string&) -> std::string { return kDeviceA; });
    for (const char* m : {"falcon.accountBind", "falcon.accountUnbind",
                          "falcon.accountDevices"}) {
        json r = call(m);
        ASSERT_TRUE(r.contains("error")) << std::string(m) << " " << r.dump();
        EXPECT_EQ(r["error"]["code"], -32002) << m;
    }

    // 接表但缺头：拒；验签失败：拒
    const auto path = temp_store_path("unverified");
    AccountDeviceStore ledger(path.string());
    server.set_account_device_store(&ledger);
    json no_hdr = call("falcon.accountDevices");
    ASSERT_TRUE(no_hdr.contains("error"));
    EXPECT_EQ(no_hdr["error"]["code"], -32002);
    server.set_strong_identity_verifier(
        [](const std::string&) -> std::string { return std::string{}; });
    json forged = post({{"jsonrpc", "2.0"}, {"id", 1},
                        {"method", "falcon.accountBind"},
                        {"params", json::array()}});
    ASSERT_TRUE(forged.contains("error"));
    EXPECT_EQ(forged["error"]["code"], -32002);
    EXPECT_TRUE(ledger.devices().empty());
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

} // namespace
