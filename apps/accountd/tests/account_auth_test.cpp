/**
 * @file account_auth_test.cpp
 * @brief M1 认证面 loopback 验收（§6 行 ACC-SRV-001）：注册→登录→
 *        多端会话列表→踢除全链、refresh 旋转 + 重放连锁撤销、注销
 *        即失效、码 TTL / 5 次失败作废 / 限频 429+Retry-After、
 *        防枚举字节级同形、purpose 绑定、注册面关闭时登录不受影响
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "account_auth_fixture.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <regex>
#include <string>

namespace falcon::accountd::test {

namespace {

using nlohmann::json;

std::string session_id_of(const json& item)
{
    return std::to_string(item["id"].get<std::int64_t>());
}

/// FLCN-XXXXX-XXXXX（Crockford：不含 I/L/O/U；全长 16）
bool is_falcon_id_shape(const std::string& id)
{
    const std::string alpha = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    if (id.rfind("FLCN-", 0) != 0 || id.size() != 16 ||
        id[10] != '-') {
        return false;
    }
    for (std::size_t i = 5; i < id.size(); ++i) {
        if (i == 10) continue;
        if (alpha.find(id[i]) == std::string::npos) return false;
    }
    return true;
}

/// 从 200 应答体取三件套
struct Tokens
{
    std::string access;
    std::string refresh;
    std::int64_t expires_in = 0;
};

Tokens tokens_of(const json& body)
{
    Tokens t;
    t.access = body.at("access_token").get<std::string>();
    t.refresh = body.at("refresh_token").get<std::string>();
    t.expires_in = body.at("expires_in").get<std::int64_t>();
    return t;
}

} // namespace

// 注册：分配 FLCN 形态 Falcon ID；同邮箱再登录复用同一 ID（F16）
TEST_F(AuthFixture, RegisterIssuesFalconIdAndLoginReusesIt)
{
    const uint16_t port = accountd_port();
    const std::string addr = email("@reg.test");
    const json reg = register_or_login(port, addr, "register");
    const Tokens t1 = tokens_of(reg);

    EXPECT_EQ(t1.expires_in, 900);  // access 15 min（§5 默认）
    EXPECT_TRUE(is_falcon_id_shape(reg["user"]["falcon_id"]
                                       .get<std::string>()));
    EXPECT_EQ(reg["user"]["email"], addr);
    EXPECT_TRUE(reg["user"]["email_verified"].get<bool>());

    // 登录复用同一 Falcon ID（60s 窗口滑出后请求）
    clock()->advance(61);
    const json login = register_or_login(port, addr, "login");
    EXPECT_EQ(login["user"]["falcon_id"], reg["user"]["falcon_id"]);
    EXPECT_NE(tokens_of(login).refresh, t1.refresh);
}

// §6 M1 全链：注册→双端登录→会话列表 current 标→踢除→被踢端即失效
TEST_F(AuthFixture, MultiDeviceSessionListCurrentFlagAndKick)
{
    const uint16_t port = accountd_port();
    const std::string addr = email("@chain.test");

    const json dev1 = register_or_login(port, addr, "register");
    clock()->advance(61);
    const json dev2 = register_or_login(port, addr, "login");
    clock()->advance(61);
    const json dev3 = register_or_login(port, addr, "login");

    // 列表 3 条，恰好一条 current（本请求自己的会话）
    const HttpResponse list = http_request(
        port, "GET", "/api/v1/sessions", "", {bearer(dev3["access_token"])});
    ASSERT_EQ(list.status, 200);
    const json sessions = json::parse(list.body)["sessions"];
    ASSERT_EQ(sessions.size(), 3U);
    int current_count = 0;
    std::string current_id;
    for (const auto& s : sessions) {
        if (s["current"].get<bool>()) {
            ++current_count;
            current_id = session_id_of(s);
        }
        EXPECT_TRUE(s.contains("id"));
        EXPECT_TRUE(s.contains("created_at"));
        EXPECT_TRUE(s.contains("last_seen_at"));
    }
    EXPECT_EQ(current_count, 1);

    // dev3 踢 dev1 的会话
    const std::string dev1_sid = session_id_of(sessions[0]);
    EXPECT_NE(dev1_sid, current_id);
    const HttpResponse kick = http_request(
        port, "DELETE",
        ("/api/v1/sessions/" + dev1_sid).c_str(), "",
        {bearer(dev3["access_token"])});
    EXPECT_EQ(kick.status, 204);

    // 被踢端立即失效（A11：每请求查会话行）
    const HttpResponse kicked_list = http_request(
        port, "GET", "/api/v1/sessions", "", {bearer(dev1["access_token"])});
    EXPECT_EQ(kicked_list.status, 401);
    const json refresh_body = {{"refresh_token",
                                tokens_of(dev1).refresh}};
    const HttpResponse kicked_refresh = http_request(
        port, "POST", "/api/v1/auth/refresh", refresh_body.dump());
    EXPECT_EQ(kicked_refresh.status, 401);

    // 踢除不放大：dev2/dev3 不受影响（被踢 ≠ 重放，无连锁撤销）
    const HttpResponse rest = http_request(
        port, "GET", "/api/v1/sessions", "", {bearer(dev3["access_token"])});
    ASSERT_EQ(rest.status, 200);
    EXPECT_EQ(json::parse(rest.body)["sessions"].size(), 2U);
}

// refresh 旋转：旧行消费出新行；重放旧 token = 失窃信号 → 全端撤销
TEST_F(AuthFixture, RefreshRotationAndReplayRevokesAllSessions)
{
    const uint16_t port = accountd_port();
    const std::string addr = email("@rot.test");
    const json dev1 = register_or_login(port, addr, "register");
    clock()->advance(61);
    const json dev2 = register_or_login(port, addr, "login");
    const Tokens t1 = tokens_of(dev1);
    const Tokens t2 = tokens_of(dev2);

    // 旋转：新 refresh ≠ 旧
    const json rotate_body = {{"refresh_token", t1.refresh}};
    const HttpResponse rotated = http_request(
        port, "POST", "/api/v1/auth/refresh", rotate_body.dump());
    ASSERT_EQ(rotated.status, 200) << rotated.body;
    const Tokens t3 = tokens_of(json::parse(rotated.body));
    EXPECT_NE(t3.refresh, t1.refresh);
    EXPECT_EQ(t3.expires_in, 900);

    // 新 access 可用；旋转后的会话在列表可见
    const HttpResponse ok = http_request(port, "GET", "/api/v1/sessions",
                                         "", {bearer(t3.access)});
    ASSERT_EQ(ok.status, 200);

    // 重放旧 refresh：401 + 连锁撤销（dev2 与旋转后的会话全灭）
    const HttpResponse replay = http_request(
        port, "POST", "/api/v1/auth/refresh", rotate_body.dump());
    EXPECT_EQ(replay.status, 401);
    const HttpResponse dev2_dead = http_request(
        port, "GET", "/api/v1/sessions", "", {bearer(t2.access)});
    EXPECT_EQ(dev2_dead.status, 401);
    const HttpResponse rotated_dead = http_request(
        port, "GET", "/api/v1/sessions", "", {bearer(t3.access)});
    EXPECT_EQ(rotated_dead.status, 401);
    const json t3_refresh_body = {{"refresh_token", t3.refresh}};
    const HttpResponse t3_refresh = http_request(
        port, "POST", "/api/v1/auth/refresh", t3_refresh_body.dump());
    EXPECT_EQ(t3_refresh.status, 401);
}

// 注销即失效：access 与 refresh 同时报废
TEST_F(AuthFixture, LogoutInvalidatesSession)
{
    const uint16_t port = accountd_port();
    const std::string addr = email("@out.test");
    const Tokens t = tokens_of(
        register_or_login(port, addr, "register"));

    const HttpResponse out = http_request(port, "POST", "/api/v1/auth/logout",
                                          "", {bearer(t.access)});
    EXPECT_EQ(out.status, 204);

    const HttpResponse dead_list = http_request(
        port, "GET", "/api/v1/sessions", "", {bearer(t.access)});
    EXPECT_EQ(dead_list.status, 401);
    const json refresh_body = {{"refresh_token", t.refresh}};
    const HttpResponse dead_refresh = http_request(
        port, "POST", "/api/v1/auth/refresh", refresh_body.dump());
    EXPECT_EQ(dead_refresh.status, 401);
}

// 码防爆破：错 4 次 invalid_code，第 5 次 code_attempts_exhausted，
// 之后正确码也被作废闸拦下
TEST_F(AuthFixture, FiveWrongAttemptsExhaustCode)
{
    const uint16_t port = accountd_port();
    const std::string addr = email("@attempts.test");
    ASSERT_EQ(post_code(port, addr, "register").status, 202);
    const std::string code = mail()->last_code_for(addr);
    ASSERT_EQ(code.size(), 6U);

    // 错码取与真码不同的确定值（真码恰为该值则换备选，防 1e-6 撞码）
    const std::string wrong = (code != "000000") ? "000000" : "111111";
    for (int i = 1; i <= 4; ++i) {
        const HttpResponse resp = post_verify(port, addr, wrong, "register");
        EXPECT_EQ(resp.status, 400);
        EXPECT_EQ(json::parse(resp.body)["error"]["code"], "invalid_code");
        (void)i;
    }
    const HttpResponse fifth = post_verify(port, addr, wrong, "register");
    EXPECT_EQ(fifth.status, 400);
    EXPECT_EQ(json::parse(fifth.body)["error"]["code"],
              "code_attempts_exhausted");

    // 正确码此时也进不去（attempts 已达上限，记录整体作废）
    const HttpResponse good = post_verify(port, addr, code, "register");
    EXPECT_EQ(good.status, 400);
    EXPECT_EQ(json::parse(good.body)["error"]["code"],
              "code_attempts_exhausted");
}

// 码 TTL：过 10 分钟正确码也退 code_expired
TEST_F(AuthFixture, CodeExpiresAfterTtl)
{
    const uint16_t port = accountd_port();
    const std::string addr = email("@ttl.test");
    ASSERT_EQ(post_code(port, addr, "register").status, 202);
    clock()->advance(601);  // TTL 600s（§5 默认）

    const std::string code = mail()->last_code_for(addr);
    ASSERT_EQ(code.size(), 6U);
    const HttpResponse resp = post_verify(port, addr, code, "register");
    EXPECT_EQ(resp.status, 400);
    EXPECT_EQ(json::parse(resp.body)["error"]["code"], "code_expired");
}

// purpose 绑定：register 的码不能验 login 面（同邮箱分键存储）
TEST_F(AuthFixture, CodeBoundToPurpose)
{
    const uint16_t port = accountd_port();
    const std::string addr = email("@purpose.test");
    ASSERT_EQ(post_code(port, addr, "register").status, 202);
    const std::string code = mail()->last_code_for(addr);
    ASSERT_EQ(code.size(), 6U);

    const HttpResponse wrong_purpose =
        post_verify(port, addr, code, "login");
    EXPECT_EQ(wrong_purpose.status, 400);
    EXPECT_EQ(json::parse(wrong_purpose.body)["error"]["code"],
              "invalid_code");
}

// 防枚举（§4）：login 面对未注册邮箱与已注册邮箱零信息差——
// code 应答 202 同形；存在性只在码验过之后才可观测（invalid_code）
TEST_F(AuthFixture, AntiEnumLoginUnregisteredEmail)
{
    const uint16_t port = accountd_port();
    const std::string known = email("@known.test");
    const std::string unknown = email("@unknown.test");
    register_or_login(port, known, "register");
    clock()->advance(61);

    const HttpResponse known_code = post_code(port, known, "login");
    const HttpResponse unknown_code = post_code(port, unknown, "login");
    ASSERT_EQ(known_code.status, 202);
    ASSERT_EQ(unknown_code.status, 202);
    // 字节级同形（防枚举探针）
    EXPECT_EQ(known_code.body, unknown_code.body);

    // 未注册邮箱走完整 login：码正确也 invalid_code
    const std::string code = mail()->last_code_for(unknown);
    ASSERT_EQ(code.size(), 6U);
    const HttpResponse verify = post_verify(port, unknown, code, "login");
    EXPECT_EQ(verify.status, 400);
    EXPECT_EQ(json::parse(verify.body)["error"]["code"], "invalid_code");

    // 邮件正文照实告知收件人（API 层零信息差，§3.1）
    bool told_unregistered = false;
    for (const auto& m : mail()->sent()) {
        if (m.to == unknown && m.body.find("尚未注册") != std::string::npos) {
            told_unregistered = true;
        }
    }
    EXPECT_TRUE(told_unregistered);
}

// 限频（§4）：每邮箱 1 次/60s → 429 带 Retry-After；窗口滑出后放行
TEST_F(AuthFixture, CodeRateLimitPerEmail429WithRetryAfter)
{
    const uint16_t port = accountd_port();
    const std::string addr = email("@ratelimit.test");
    ASSERT_EQ(post_code(port, addr, "register").status, 202);

    const HttpResponse second = post_code(port, addr, "register");
    ASSERT_EQ(second.status, 429);
    const json err = json::parse(second.body)["error"];
    EXPECT_EQ(err["code"], "rate_limited");
    const auto it = second.headers.find("retry-after");
    ASSERT_TRUE(it != second.headers.end());
    EXPECT_GT(std::atoi(it->second.c_str()), 0);

    clock()->advance(61);
    EXPECT_EQ(post_code(port, addr, "register").status, 202);
}

// 注册面关闭（A7）：register 拦 403 registration_closed；
// 已有账号 login 完全不受影响
TEST_F(AuthFixture, RegistrationClosedRejectsRegisterButLoginWorks)
{
    const uint16_t port = accountd_port();
    install(/*registration_open=*/false);

    const std::string newcomer = email("@closed.test");
    const HttpResponse blocked = post_code(port, newcomer, "register");
    ASSERT_EQ(blocked.status, 403);
    EXPECT_EQ(json::parse(blocked.body)["error"]["code"],
              "registration_closed");

    // 已注册邮箱 login 照常（users 表直插已知账号）
    const std::string existing = email("@existing.test");
    seed_user(*db_, existing, "FLCN-TEST00-00000", clock()->now_s());
    const json login = register_or_login(port, existing, "login");
    EXPECT_EQ(login["user"]["falcon_id"], "FLCN-TEST00-00000");
}

} // namespace falcon::accountd::test
