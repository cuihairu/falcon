/**
 * @file account_device_attestation_http_test.cpp
 * @brief 强身份生产装配测试（todo ACC-SRV-006）：daemon id 映射；
 *        归属判定（bound / 解绑负缓存 / 查无 / 无结论不缓存）；
 *        进程内真 accountd：lookup 面逐态判定 + 绑定设备声明验签全链。
 *
 * @author Falcon Team
 * @date 2025-12-27
 */

#include "account_auth_fixture.hpp"

#include "falcon/accountd/attested_device.hpp"
#include "falcon/accountd/device_claim_verifier.hpp"
#include "falcon/accountd/device_claim_wire.hpp"

#include <gtest/gtest.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#else
#include <csignal>
#endif

namespace falcon::accountd::test {

#ifndef _WIN32
// 本文件用 curl 回环访问进程内 accountd：gtest 主进程若在 curl 句柄
// 关闭的竞赛里对已断连 socket 写，POSIX 默认 SIGPIPE 进程级终止
struct ClaimHttpSigpipeImmunity {
    ClaimHttpSigpipeImmunity() { ::signal(SIGPIPE, SIG_IGN); }
};
const ClaimHttpSigpipeImmunity claim_http_sigpipe_immunity;
#endif

using falcon::accountd::AttestedDevice;
using falcon::accountd::AttestedDeviceRegistry;
using falcon::accountd::DeviceClaim;
using falcon::accountd::DeviceLookup;
using falcon::accountd::DeviceLookupVerdict;
using falcon::accountd::DeviceClaimVerifier;

namespace {

std::string claim_header(const TestDeviceKey& key, const std::string& nonce,
                         const std::string& signature = {})
{
    DeviceClaim claim;
    claim.device_id = "dev-http";
    claim.public_key_b64url = key.pub_b64url();
    claim.fingerprint = device_fingerprint_hex(key.pub32());
    claim.nonce = nonce;
    claim.signature_b64url =
        signature.empty()
            ? base64url_encode(key.sign(attest_signing_message(nonce)))
            : signature;
    return encode_device_claim(claim);
}

/// 本地验签机架：公钥即身份登记集 + 脚本化归属判定
struct LookupRig {
    DeviceLookupVerdict verdict = DeviceLookupVerdict::kBound;
    int lookup_calls = 0;
    DeviceClaimVerifier verifier;

    LookupRig()
        : verifier(std::make_shared<AttestedDeviceRegistry>(
                       [](const std::string&) -> std::optional<AttestedDevice> {
                           return AttestedDevice{};
                       }),
                   [this](const std::string&) {
                       ++lookup_calls;
                       return verdict;
                   })
    {
    }
};

/// fresh nonce 生成器：每调用一次取一枚不同的声明 nonce
struct NonceSource {
    int seq = 0;
    std::string next() { return "nonce-" + std::to_string(++seq); }
};

} // namespace

TEST(DeviceAttestationProduction, MapsAccountFingerprintToDaemonId)
{
    const auto map = falcon::accountd::account_fingerprint_to_daemon_id();
    const std::string fp = "0123456789abcdef0123456789abcdef";
    const std::string id = map(fp);
    EXPECT_EQ(id.size(), 64u);
    EXPECT_EQ(id.rfind(fp, 0), 0u);
    // 畸形/大写/长度不符 → 空（判拒，不猜）
    EXPECT_TRUE(map("").empty());
    EXPECT_TRUE(map(fp.substr(0, 31)).empty());
    EXPECT_TRUE(map("0123456789ABCDEF0123456789ABCDEF").empty());
    EXPECT_TRUE(map("g123456789abcdef0123456789abcdef").empty());
}

TEST(DeviceAttestationProduction, BoundPassesAndRevokedIsCached)
{
    TestDeviceKey key;
    LookupRig rig;
    NonceSource nonces;
    const auto first = rig.verifier.verify_header(claim_header(key, nonces.next()));
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->fingerprint, device_fingerprint_hex(key.pub32()));
    // 机架未给投影：身份 id = 指纹原文；64 hex 投影见 from_core 全链
    EXPECT_EQ(first->device_id, first->fingerprint);
    EXPECT_EQ(rig.lookup_calls, 1);

    // 解绑：账号服务「非 bound」→ 拒；随后窗内的新声明直接走负缓存，
    // 不再触网
    rig.verdict = DeviceLookupVerdict::kUnregistered;
    EXPECT_FALSE(rig.verifier.verify_header(claim_header(key, nonces.next()))
                     .has_value());
    EXPECT_EQ(rig.lookup_calls, 2);
    EXPECT_FALSE(rig.verifier.verify_header(claim_header(key, nonces.next()))
                     .has_value());
    EXPECT_EQ(rig.lookup_calls, 2);
}

TEST(DeviceAttestationProduction, InconclusiveAndUnregisteredVerdicts)
{
    TestDeviceKey key;
    LookupRig rig;
    NonceSource nonces;
    // 网络失败类结论：不缓存，下次照常询问
    rig.verdict = DeviceLookupVerdict::kInconclusive;
    EXPECT_FALSE(rig.verifier.verify_header(claim_header(key, nonces.next()))
                     .has_value());
    EXPECT_FALSE(rig.verifier.verify_header(claim_header(key, nonces.next()))
                     .has_value());
    EXPECT_EQ(rig.lookup_calls, 2);

    // 查无此设备：负缓存生效
    rig.verdict = DeviceLookupVerdict::kUnregistered;
    EXPECT_FALSE(rig.verifier.verify_header(claim_header(key, nonces.next()))
                     .has_value());
    EXPECT_FALSE(rig.verifier.verify_header(claim_header(key, nonces.next()))
                     .has_value());
    EXPECT_EQ(rig.lookup_calls, 3);
}

TEST(DeviceAttestationProduction, LocalFailureSkipsAccountCheck)
{
    TestDeviceKey key;
    LookupRig rig;
    NonceSource nonces;
    // 签名错：本地验签即拒，不触达账号服务
    EXPECT_FALSE(rig.verifier
                     .verify_header(
                         claim_header(key, nonces.next(),
                                      base64url_encode(std::string(64, '\x01'))))
                     .has_value());
    // 旧自报值：格式即拒
    EXPECT_FALSE(rig.verifier.verify_header(key.pub_b64url()).has_value());
    EXPECT_EQ(rig.lookup_calls, 0);
}

/// 真 accountd：注册 → bind/confirm → lookup 面（服务令牌）逐态判定
TEST_F(AuthFixture, DeviceLookupEndpointStates)
{
    const uint16_t port = accountd_port();
    const std::string addr = email("@lookup.test");
    const nlohmann::json tokens = register_or_login(port, addr, "register");
    const std::string access = tokens["access_token"].get<std::string>();
    const std::string falcon_id =
        tokens["user"]["falcon_id"].get<std::string>();
    TestDeviceKey key;
    const std::string fp = device_fingerprint_hex(key.pub32());
    auto lookup = [port, fp](const std::string& token) {
        const std::vector<std::pair<std::string, std::string>> headers =
            token.empty()
                ? std::vector<std::pair<std::string, std::string>>{}
                : std::vector<std::pair<std::string, std::string>>{
                      {"X-Falcon-Service-Token", token}};
        return http_request(port, "POST", "/api/v1/devices/lookup",
                            nlohmann::json{{"fingerprint", fp}}.dump(),
                            headers);
    };
    const std::string token = AuthFixture::lookup_token();

    // 未登记 → 404；凭据缺失/错误 → 403
    EXPECT_EQ(lookup(token).status, 404);
    EXPECT_EQ(lookup("").status, 403);
    EXPECT_EQ(lookup("wrong").status, 403);
    // 指纹形状非法 → 400（令牌面放行后）
    const HttpResponse bad_fp = http_request(
        port, "POST", "/api/v1/devices/lookup",
        nlohmann::json{{"fingerprint", ""}}.dump(),
        {{"X-Falcon-Service-Token", token}});
    EXPECT_EQ(bad_fp.status, 400) << bad_fp.body;

    const nlohmann::json bind = {
        {"falcon_id", falcon_id},
        {"signing_pub", key.pub_b64url()},
        {"x25519_pub", key.pub_b64url()},
        {"name", "lookup-device"},
        {"display_code", "L1K2P3"}};
    const HttpResponse bind_resp = http_request(
        port, "POST", "/api/v1/devices/bind-requests", bind.dump());
    ASSERT_EQ(bind_resp.status, 202) << bind_resp.body;
    const std::int64_t device_id =
        nlohmann::json::parse(bind_resp.body)["request_id"].get<std::int64_t>();
    // pending → 403 not in service
    EXPECT_EQ(lookup(token).status, 403);
    const HttpResponse confirm = http_request(
        port, "POST",
        ("/api/v1/devices/" + std::to_string(device_id) + "/confirm").c_str(),
        "", {bearer(access)});
    ASSERT_EQ(confirm.status, 200) << confirm.body;
    // bound → 200
    const HttpResponse bound = lookup(token);
    ASSERT_EQ(bound.status, 200) << bound.body;
    EXPECT_EQ(nlohmann::json::parse(bound.body)["state"], "bound");
    // 解绑 → 403 not in service
    const HttpResponse del = http_request(
        port, "DELETE", ("/api/v1/devices/" + std::to_string(device_id)).c_str(),
        "", {bearer(access)});
    ASSERT_EQ(del.status, 204) << del.body;
    EXPECT_EQ(lookup(token).status, 403);
}

/// 真 accountd + `from_core` 生产装配：服务令牌 lookup 判 bound 后放行；
/// 解绑后新声明拒（lookup 403 → 非 bound）
TEST_F(AuthFixture, FromCoreVerifiesBoundDeviceEndToEnd)
{
    const uint16_t port = accountd_port();
    const std::string addr = email("@claim.test");
    const nlohmann::json tokens = register_or_login(port, addr, "register");
    const std::string access = tokens["access_token"].get<std::string>();
    const std::string falcon_id =
        tokens["user"]["falcon_id"].get<std::string>();
    TestDeviceKey key;
    const std::string fp = device_fingerprint_hex(key.pub32());

    const nlohmann::json bind = {
        {"falcon_id", falcon_id},
        {"signing_pub", key.pub_b64url()},
        {"x25519_pub", key.pub_b64url()},
        {"name", "claim-device"},
        {"display_code", "C1D2E3"}};
    const HttpResponse bind_resp = http_request(
        port, "POST", "/api/v1/devices/bind-requests", bind.dump());
    ASSERT_EQ(bind_resp.status, 202) << bind_resp.body;
    const std::int64_t device_id =
        nlohmann::json::parse(bind_resp.body)["request_id"].get<std::int64_t>();
    const HttpResponse confirm = http_request(
        port, "POST",
        ("/api/v1/devices/" + std::to_string(device_id) + "/confirm").c_str(),
        "", {bearer(access)});
    ASSERT_EQ(confirm.status, 200) << confirm.body;

    const std::string base = "http://127.0.0.1:" + std::to_string(port);
    const auto verifier =
        DeviceClaimVerifier::from_core(base, AuthFixture::lookup_token());
    NonceSource nonces;

    // 绑定设备：本地验签 + 账号服务 bound → 放行，daemon id = 64 hex
    const auto ok = verifier->verify_header(claim_header(key, nonces.next()));
    ASSERT_TRUE(ok.has_value());
    EXPECT_EQ(ok->fingerprint, fp);
    EXPECT_EQ(ok->device_id.size(), 64u);
    EXPECT_EQ(ok->device_id.rfind(fp, 0), 0u);

    // 令牌错：lookup 403（令牌错∪未在服务，不可区分）→ 无结论，不放行
    const auto bad_token =
        DeviceClaimVerifier::from_core(base, "wrong-token");
    EXPECT_FALSE(bad_token->verify_header(claim_header(key, nonces.next()))
                     .has_value());

    // 解绑即失权：新声明拒
    const HttpResponse del = http_request(
        port, "DELETE", ("/api/v1/devices/" + std::to_string(device_id)).c_str(),
        "", {bearer(access)});
    ASSERT_EQ(del.status, 204) << del.body;
    EXPECT_FALSE(verifier->verify_header(claim_header(key, nonces.next()))
                     .has_value());
}

/// lookup 客户端逐应答映射：200 bound / 404 查无 / 401 令牌错 / 403 不可区分
/// 一律无结论；地址不可达亦无结论
TEST_F(AuthFixture, HttpLookupMapsStatuses)
{
    const uint16_t port = accountd_port();
    const std::string base = "http://127.0.0.1:" + std::to_string(port);
    const std::string addr = AuthFixture::email("@httpmap.test");
    const nlohmann::json tokens =
        AuthFixture::register_or_login(port, addr, "register");
    const std::string access = tokens["access_token"].get<std::string>();
    const std::string falcon_id =
        tokens["user"]["falcon_id"].get<std::string>();
    const std::string x25519 = std::string(43, 'A');
    TestDeviceKey key;
    const std::string fp = device_fingerprint_hex(key.pub32());
    const std::string token = AuthFixture::lookup_token();

    const auto lookup = falcon::accountd::make_http_device_lookup(base, token, 3000);
    const auto bad_token =
        falcon::accountd::make_http_device_lookup(base, "wrong-token", 3000);
    const auto unreachable = falcon::accountd::make_http_device_lookup(
        "http://127.0.0.1:1", token, 500);

    EXPECT_EQ(lookup(fp), DeviceLookupVerdict::kUnregistered);
    EXPECT_EQ(bad_token(fp), DeviceLookupVerdict::kInconclusive);
    EXPECT_EQ(unreachable(fp), DeviceLookupVerdict::kInconclusive);

    const nlohmann::json bind = {{"falcon_id", falcon_id},
                                 {"signing_pub", key.pub_b64url()},
                                 {"x25519_pub", x25519},
                                 {"name", "map-device"},
                                 {"display_code", "M1A2P3"}};
    const HttpResponse bind_resp = http_request(
        port, "POST", "/api/v1/devices/bind-requests", bind.dump());
    ASSERT_EQ(bind_resp.status, 202) << bind_resp.body;
    const std::int64_t device_id =
        nlohmann::json::parse(bind_resp.body)["request_id"].get<std::int64_t>();
    // pending 与令牌错同为 403：不可区分 → 无结论
    EXPECT_EQ(lookup(fp), DeviceLookupVerdict::kInconclusive);
    EXPECT_EQ(http_request(port, "POST",
                           ("/api/v1/devices/" + std::to_string(device_id) +
                            "/confirm")
                               .c_str(),
                           "", {bearer(access)})
                  .status,
              200);
    EXPECT_EQ(lookup(fp), DeviceLookupVerdict::kBound);
}

} // namespace falcon::accountd::test
