/**
 * @file account_device_profile_test.cpp
 * @brief M2 loopback 验收（§6 行 ACC-SRV-002）：pending→已登录会话
 *        confirm→bound→challenge/attest 通过；解绑后 attest 403（失权
 *        即验）；资料面昵称/头像（ETag/304、上限）；换邮箱后 falcon_id/
 *        资料/设备不变；新邮箱占用拒改。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "account_auth_fixture.hpp"

#include <gtest/gtest.h>

#include <string>

namespace falcon::accountd::test {

namespace {

using nlohmann::json;

json bind_and_confirm(uint16_t port, const json& tokens_json,
                      TestDeviceKey& key, const std::string& display_code = "A1B2C3")
{
    const std::string access = tokens_json["access_token"].get<std::string>();
    const json bind = {{"falcon_id", tokens_json["user"]["falcon_id"]},
                       {"signing_pub", key.pub_b64url()},
                       {"x25519_pub", key.pub_b64url()},
                       {"name", "test-device"},
                       {"display_code", display_code}};
    const HttpResponse bind_resp =
        http_request(port, "POST", "/api/v1/devices/bind-requests",
                     bind.dump());
    EXPECT_EQ(bind_resp.status, 202) << bind_resp.body;
    const json bind_body = json::parse(bind_resp.body);
    EXPECT_EQ(bind_body["state"], "pending");

    const std::string path =
        "/api/v1/devices/" + std::to_string(bind_body["request_id"]
                                                .get<std::int64_t>()) +
        "/confirm";
    const HttpResponse confirm =
        http_request(port, "POST", path.c_str(), "", {bearer(access)});
    EXPECT_EQ(confirm.status, 200) << confirm.body;
    EXPECT_EQ(json::parse(confirm.body)["state"], "bound");
    return bind_body;
}

std::string fingerprint_of_key(const TestDeviceKey& key)
{
    return sha256_hex(key.pub32()).substr(0, 32);
}

json challenge_for(uint16_t port, const std::string& fingerprint)
{
    const json body = {{"fingerprint", fingerprint}};
    const HttpResponse resp =
        http_request(port, "POST", "/api/v1/devices/challenge", body.dump());
    EXPECT_EQ(resp.status, 200) << resp.body;
    return json::parse(resp.body);
}

HttpResponse attest_with(uint16_t port, const std::string& fingerprint,
                         const std::string& nonce, const std::string& sig)
{
    const json body = {{"fingerprint", fingerprint},
                       {"nonce", nonce},
                       {"sig", base64url_encode(sig)}};
    return http_request(port, "POST", "/api/v1/devices/attest", body.dump());
}

} // namespace

// 全链：pending → 已登录会话 confirm → bound → challenge/attest 通过
TEST_F(AuthFixture, DeviceBindConfirmAttestChain)
{
    const uint16_t port = accountd_port();
    const std::string addr = email("@dev.test");
    const json tokens = register_or_login(port, addr, "register");

    TestDeviceKey key;
    const json bind = bind_and_confirm(port, tokens, key);
    const std::string fp = fingerprint_of_key(key);

    // 已登录会话视角：confirm 后 devices[] 恰有该 bound 行，pending 清空
    const HttpResponse list = http_request(port, "GET", "/api/v1/devices",
                                           "",
                                           {bearer(tokens["access_token"])});
    ASSERT_EQ(list.status, 200) << list.body;
    const json listed = json::parse(list.body);
    ASSERT_EQ(listed["devices"].size(), 1U);
    EXPECT_EQ(listed["devices"][0]["state"], "bound");
    EXPECT_EQ(listed["devices"][0]["fingerprint"], fp);
    EXPECT_TRUE(listed["pending"].empty());
    EXPECT_EQ(listed["devices"][0]["id"], bind["request_id"]);

    // challenge → Ed25519 签 sha256(nonce) → attest
    const json chal = challenge_for(port, fp);
    const std::string nonce = chal["nonce"].get<std::string>();
    ASSERT_GT(chal["expires_at"].get<std::int64_t>(), clock()->now_s());
    const HttpResponse attest = attest_with(
        port, fp, nonce, key.sign(sha256_hex(nonce)));
    ASSERT_EQ(attest.status, 200) << attest.body;
    const json att = json::parse(attest.body);
    EXPECT_EQ(att["state"], "bound");
    EXPECT_EQ(att["user_falcon_id"], tokens["user"]["falcon_id"]);

    // nonce 单次消费：同 nonce 重放 → 403
    const HttpResponse replay = attest_with(
        port, fp, nonce, key.sign(sha256_hex(nonce)));
    EXPECT_EQ(replay.status, 403);
}

// 解绑即失权：DELETE 后 attest 403（ACC-SRV-006 daemon 门的判定落点）
TEST_F(AuthFixture, UnbindRevokesAttest)
{
    const uint16_t port = accountd_port();
    const json tokens = register_or_login(port, email("@unbind.test"), "register");
    TestDeviceKey key;
    const json bind = bind_and_confirm(port, tokens, key);
    const std::string fp = fingerprint_of_key(key);
    const std::string access = tokens["access_token"].get<std::string>();

    const HttpResponse del = http_request(
        port, "DELETE",
        ("/api/v1/devices/" +
         std::to_string(bind["request_id"].get<std::int64_t>()))
            .c_str(),
        "", {bearer(access)});
    ASSERT_EQ(del.status, 204);

    // challenge 仍可签发（设备行在，指纹可查），attest 一律 403
    const json chal = challenge_for(port, fp);
    const HttpResponse attest = attest_with(
        port, fp, chal["nonce"].get<std::string>(),
        key.sign(sha256_hex(chal["nonce"].get<std::string>())));
    EXPECT_EQ(attest.status, 403);
    EXPECT_EQ(json::parse(attest.body)["error"]["code"], "forbidden");

    // 设备列里 state 明出 revoked
    const HttpResponse list = http_request(port, "GET", "/api/v1/devices", "",
                                           {bearer(access)});
    const json listed = json::parse(list.body);
    ASSERT_EQ(listed["devices"].size(), 1U);
    EXPECT_EQ(listed["devices"][0]["state"], "revoked");
}

// 错签 / 过期 nonce 一律 403
TEST_F(AuthFixture, AttestRejectsWrongSignatureAndExpiredNonce)
{
    const uint16_t port = accountd_port();
    const json tokens = register_or_login(port, email("@att.test"), "register");
    TestDeviceKey key;
    bind_and_confirm(port, tokens, key);
    const std::string fp = fingerprint_of_key(key);

    // 另一把钥匙的签名 → 403
    TestDeviceKey other;
    const json chal1 = challenge_for(port, fp);
    const std::string nonce1 = chal1["nonce"].get<std::string>();
    const HttpResponse wrong_sig = attest_with(
        port, fp, nonce1, other.sign(sha256_hex(nonce1)));
    EXPECT_EQ(wrong_sig.status, 403);

    // 过期 nonce（TTL 60s）→ 403
    const json chal2 = challenge_for(port, fp);
    const std::string nonce2 = chal2["nonce"].get<std::string>();
    clock()->advance(61);
    const HttpResponse expired = attest_with(
        port, fp, nonce2, key.sign(sha256_hex(nonce2)));
    EXPECT_EQ(expired.status, 403);
    EXPECT_EQ(json::parse(expired.body)["error"]["message"],
              "nonce invalid or expired");
}

// 资料面：昵称读写 + 头像字节/ETag/304 + 上限拒绝
TEST_F(AuthFixture, ProfileNicknameAvatarEtAgAndLimits)
{
    const uint16_t port = accountd_port();
    const json tokens = register_or_login(port, email("@prof.test"), "register");
    const std::string access = tokens["access_token"].get<std::string>();

    // 昵称
    const json nick_body = {{"nickname", "猎鹰用户"}};
    const HttpResponse put_nick = http_request(
        port, "PUT", "/api/v1/profile", nick_body.dump(), {bearer(access)});
    ASSERT_EQ(put_nick.status, 200) << put_nick.body;
    const HttpResponse prof = http_request(port, "GET", "/api/v1/profile", "",
                                           {bearer(access)});
    ASSERT_EQ(prof.status, 200);
    const json p = json::parse(prof.body);
    EXPECT_EQ(p["nickname"], "猎鹰用户");
    EXPECT_EQ(p["falcon_id"], tokens["user"]["falcon_id"]);
    EXPECT_TRUE(p["avatar_url"].is_null());

    // 头像：字节级回放 + ETag = sha256(avatar) + If-None-Match 304
    const std::string avatar = "PNG-AVATAR-BYTES-0123456789";
    const HttpResponse put_av = http_request(
        port, "PUT", "/api/v1/profile/avatar", avatar,
        {bearer(access), {"Content-Type", "image/png"}});
    ASSERT_EQ(put_av.status, 200) << put_av.body;
    EXPECT_EQ(json::parse(put_av.body)["avatar_url"], "/api/v1/profile/avatar");

    const HttpResponse get_av = http_request(
        port, "GET", "/api/v1/profile/avatar", "", {bearer(access)});
    ASSERT_EQ(get_av.status, 200);
    EXPECT_EQ(get_av.body, avatar);
    const std::string etag = sha256_hex(avatar);
    ASSERT_EQ(get_av.headers.at("etag"), "\"" + etag + "\"");
    EXPECT_EQ(get_av.headers.at("content-type"), "image/png");

    const HttpResponse cached = http_request(
        port, "GET", "/api/v1/profile/avatar", "",
        {bearer(access), {"If-None-Match", "\"" + etag + "\""}});
    EXPECT_EQ(cached.status, 304);

    // 上限拒绝：头像超限 / 类型不对 / 昵称超长
    install(/*registration_open=*/true, /*avatar_max_bytes=*/8);
    const HttpResponse too_big = http_request(
        port, "PUT", "/api/v1/profile/avatar", avatar,
        {bearer(access), {"Content-Type", "image/png"}});
    EXPECT_EQ(too_big.status, 400);
    install(/*registration_open=*/true);
    clock()->advance(61);
    const HttpResponse bad_type = http_request(
        port, "PUT", "/api/v1/profile/avatar", "xx",
        {bearer(access), {"Content-Type", "text/plain"}});
    EXPECT_EQ(bad_type.status, 400);
    const json long_nick = {{"nickname", std::string(65, 'x')}};
    const HttpResponse bad_nick = http_request(
        port, "PUT", "/api/v1/profile", long_nick.dump(), {bearer(access)});
    EXPECT_EQ(bad_nick.status, 400);
}

// 换邮箱：falcon_id / 资料 / 设备不变；新邮箱占用拒改
TEST_F(AuthFixture, EmailChangeKeepsIdentityAndRejectsOccupied)
{
    const uint16_t port = accountd_port();
    const std::string old_addr = email("@old.test");
    const json tokens = register_or_login(port, old_addr, "register");
    const std::string access = tokens["access_token"].get<std::string>();
    const std::string falcon_id = tokens["user"]["falcon_id"];

    const json nick_body = {{"nickname", "保留昵称"}};
    ASSERT_EQ(http_request(port, "PUT", "/api/v1/profile", nick_body.dump(),
                           {bearer(access)})
                  .status,
              200);
    const std::string avatar = "AVATAR-KEEP-ME";
    ASSERT_EQ(http_request(port, "PUT", "/api/v1/profile/avatar", avatar,
                           {bearer(access), {"Content-Type", "image/png"}})
                  .status,
              200);
    TestDeviceKey key;
    bind_and_confirm(port, tokens, key);
    const std::string fp = fingerprint_of_key(key);

    // 新邮箱先被另一账号占用 → 阶段二 email_occupied，原绑定保持
    const std::string occupied_addr = email("@occupied.test");
    register_or_login(port, occupied_addr, "register");

    clock()->advance(61);
    const json req_body = {{"new_email", occupied_addr}};
    ASSERT_EQ(http_request(port, "POST", "/api/v1/auth/email-change/request",
                           req_body.dump(), {bearer(access)})
                  .status,
              202);
    const std::string old_code = mail()->last_code_for(old_addr);
    ASSERT_EQ(old_code.size(), 6U);
    // 阶段一：原邮箱码验过 → 向新邮箱发码（202）
    const json phase1 = {{"old_code", old_code}};
    const HttpResponse p1 = http_request(
        port, "POST", "/api/v1/auth/email-change/confirm", phase1.dump(),
        {bearer(access)});
    ASSERT_EQ(p1.status, 202) << p1.body;
    const std::string new_code = mail()->last_code_for(occupied_addr);
    ASSERT_EQ(new_code.size(), 6U);
    // 阶段二：占用检查 → 409，原邮箱不变
    const json phase2 = {{"old_code", old_code}, {"new_code", new_code}};
    const HttpResponse p2 = http_request(
        port, "POST", "/api/v1/auth/email-change/confirm", phase2.dump(),
        {bearer(access)});
    ASSERT_EQ(p2.status, 409) << p2.body;
    EXPECT_EQ(json::parse(p2.body)["error"]["code"], "email_occupied");

    // 改到空闲邮箱：走全流程 → 200，身份/资料/设备全保留
    const std::string fresh_addr = email("@fresh.test");
    clock()->advance(61);
    const json req2 = {{"new_email", fresh_addr}};
    ASSERT_EQ(http_request(port, "POST", "/api/v1/auth/email-change/request",
                           req2.dump(), {bearer(access)})
                  .status,
              202);
    const std::string old_code2 = mail()->last_code_for(old_addr);
    ASSERT_EQ(old_code2.size(), 6U);
    const json p1b = {{"old_code", old_code2}};
    ASSERT_EQ(http_request(port, "POST", "/api/v1/auth/email-change/confirm",
                           p1b.dump(), {bearer(access)})
                  .status,
              202);
    const std::string new_code2 = mail()->last_code_for(fresh_addr);
    ASSERT_EQ(new_code2.size(), 6U);
    const json p2b = {{"old_code", old_code2}, {"new_code", new_code2}};
    const HttpResponse done = http_request(
        port, "POST", "/api/v1/auth/email-change/confirm", p2b.dump(),
        {bearer(access)});
    ASSERT_EQ(done.status, 200) << done.body;
    const json done_body = json::parse(done.body);
    EXPECT_EQ(done_body["falcon_id"], falcon_id);
    EXPECT_EQ(done_body["email"], fresh_addr);

    // 资料面不变
    const HttpResponse prof = http_request(port, "GET", "/api/v1/profile", "",
                                           {bearer(access)});
    ASSERT_EQ(prof.status, 200);
    const json p = json::parse(prof.body);
    EXPECT_EQ(p["falcon_id"], falcon_id);
    EXPECT_EQ(p["email"], fresh_addr);
    EXPECT_EQ(p["nickname"], "保留昵称");
    EXPECT_EQ(p["avatar_url"], "/api/v1/profile/avatar");

    // 设备仍 bound（换绑不动设备，F16）
    const HttpResponse list = http_request(port, "GET", "/api/v1/devices", "",
                                           {bearer(access)});
    const json listed = json::parse(list.body);
    ASSERT_EQ(listed["devices"].size(), 1U);
    EXPECT_EQ(listed["devices"][0]["fingerprint"], fp);
    EXPECT_EQ(listed["devices"][0]["state"], "bound");
}

} // namespace falcon::accountd::test