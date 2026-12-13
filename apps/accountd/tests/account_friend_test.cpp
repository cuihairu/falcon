/**
 * @file account_friend_test.cpp
 * @brief M3 loopback 验收（§6 行 ACC-SRV-003）：F17 好友关系全状态机——
 *        请求/接受/忽略/撤回/双向解除，accepted 后任一端移除，
 *        「两边共享同一关系版本」（accept/remove 双方 friend_list_version
 *        同步 +1，客户端按 version 拉全量）。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "account_auth_fixture.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

namespace falcon::accountd::test {

namespace {

using nlohmann::json;

json req_friend(uint16_t port, const std::string& token,
                const std::string& target)
{
    const HttpResponse resp = http_request(
        port, "POST", "/api/v1/friends/requests",
        json{{"target_falcon_id", target}}.dump(), {bearer(token)});
    EXPECT_EQ(resp.status, 201) << resp.body;
    return json::parse(resp.body);
}

json list_friends(uint16_t port, const std::string& token)
{
    const HttpResponse resp =
        http_request(port, "GET", "/api/v1/friends", "", {bearer(token)});
    EXPECT_EQ(resp.status, 200) << resp.body;
    return json::parse(resp.body);
}

} // namespace

// F17 全状态机：请求 → 忽略 → 重新请求 → 接受 → 双向解除（版本双 +1）
TEST_F(AuthFixture, FriendRequestAcceptRemoveStateMachine)
{
    const uint16_t port = accountd_port();
    const json a = register_or_login(port, email("@fa.test"), "register");
    const json b = register_or_login(port, email("@fb.test"), "register");
    const std::string a_token = a["access_token"];
    const std::string b_token = b["access_token"];
    const std::string a_id = a["user"]["falcon_id"];
    const std::string b_id = b["user"]["falcon_id"];

    // a 向 b 发申请 → 201 {request_id, state:"pending"}
    const json req_body = req_friend(port, a_token, b_id);
    const int64_t req_id = req_body["request_id"];
    EXPECT_EQ(req_body["state"], "pending");

    // 同 pending 重复申请 → 幂等 201 原 id
    const HttpResponse dup = http_request(
        port, "POST", "/api/v1/friends/requests",
        json{{"target_falcon_id", b_id}}.dump(), {bearer(a_token)});
    ASSERT_EQ(dup.status, 201) << dup.body;
    EXPECT_EQ(json::parse(dup.body)["request_id"], req_id);

    // 反向 pending → 409 friend_state；自己 → 409；不存在 → 404
    EXPECT_EQ(http_request(port, "POST", "/api/v1/friends/requests",
                          json{{"target_falcon_id", a_id}}.dump(),
                          {bearer(b_token)})
                  .status,
              409);
    EXPECT_EQ(http_request(port, "POST", "/api/v1/friends/requests",
                          json{{"target_falcon_id", a_id}}.dump(),
                          {bearer(a_token)})
                  .status,
              409);
    EXPECT_EQ(http_request(port, "POST", "/api/v1/friends/requests",
                          json{{"target_falcon_id", "NOPE1234"}}.dump(),
                          {bearer(a_token)})
                  .status,
              404);

    // 初始双方好友视图 version 0 空
    EXPECT_EQ(list_friends(port, a_token)["version"], 0);
    EXPECT_EQ(list_friends(port, b_token)["version"], 0);

    // b 收件箱可见 incoming（from=a），a 发件箱可见 outgoing（to=b）
    const json b_reqs = json::parse(http_request(
        port, "GET", "/api/v1/friends/requests", "", {bearer(b_token)}).body);
    ASSERT_EQ(b_reqs["incoming"].size(), 1U);
    EXPECT_EQ(b_reqs["incoming"][0]["id"], req_id);
    EXPECT_EQ(b_reqs["incoming"][0]["from"]["falcon_id"], a_id);
    EXPECT_EQ(b_reqs["outgoing"].size(), 0U);
    const json a_reqs = json::parse(http_request(
        port, "GET", "/api/v1/friends/requests", "", {bearer(a_token)}).body);
    ASSERT_EQ(a_reqs["outgoing"].size(), 1U);
    EXPECT_EQ(a_reqs["outgoing"][0]["to"]["falcon_id"], b_id);

    // b 忽略 → 204；此后 a 撤回（非 pending）→ 409
    ASSERT_EQ(http_request(port, "POST",
                          ("/api/v1/friends/requests/" +
                           std::to_string(req_id) + "/ignore")
                              .c_str(),
                          "", {bearer(b_token)})
                  .status,
              204);
    EXPECT_EQ(http_request(port, "DELETE",
                          ("/api/v1/friends/requests/" +
                           std::to_string(req_id))
                              .c_str(),
                          "", {bearer(a_token)})
                  .status,
              409);

    // 忽略后申请行仍在（状态机可查）；重新请求 → 同一行回 pending，b 接受
    const json req2 = req_friend(port, a_token, b_id);
    EXPECT_EQ(req2["request_id"], req_id);
    EXPECT_EQ(http_request(port, "POST",
                          ("/api/v1/friends/requests/" +
                           std::to_string(req_id) + "/accept")
                              .c_str(),
                          "", {bearer(b_token)})
                  .status,
              200);

    // 双方 version 1 且各见对方
    const json a_friends = list_friends(port, a_token);
    EXPECT_EQ(a_friends["version"], 1);
    ASSERT_EQ(a_friends["friends"].size(), 1U);
    EXPECT_EQ(a_friends["friends"][0]["falcon_id"], b_id);
    const json b_friends = list_friends(port, b_token);
    EXPECT_EQ(b_friends["version"], 1);
    ASSERT_EQ(b_friends["friends"].size(), 1U);
    EXPECT_EQ(b_friends["friends"][0]["falcon_id"], a_id);

    // 任一端可解除：a 移除 b → 204；双方 version 2、列表空、再除 404
    EXPECT_EQ(http_request(port, "DELETE",
                          ("/api/v1/friends/" + b_id).c_str(), "",
                          {bearer(a_token)})
                  .status,
              204);
    EXPECT_EQ(list_friends(port, a_token)["version"], 2);
    EXPECT_EQ(list_friends(port, b_token)["version"], 2);
    EXPECT_TRUE(list_friends(port, a_token)["friends"].empty());
    EXPECT_TRUE(list_friends(port, b_token)["friends"].empty());
    EXPECT_EQ(http_request(port, "DELETE",
                          ("/api/v1/friends/" + a_id).c_str(), "",
                          {bearer(b_token)})
                  .status,
              404);
    // 旧申请 id 已随关系行删除 → 接受 404
    EXPECT_EQ(http_request(port, "POST",
                          ("/api/v1/friends/requests/" +
                           std::to_string(req_id) + "/accept")
                              .c_str(),
                          "", {bearer(b_token)})
                  .status,
              404);
}

TEST_F(AuthFixture, FriendPresenceTracksRecentAuthenticatedActivity)
{
    const uint16_t port = accountd_port();
    const json a = register_or_login(port, email("@presence-a.test"), "register");
    const json b = register_or_login(port, email("@presence-b.test"), "register");
    const std::string a_token = a["access_token"];
    const std::string b_token = b["access_token"];
    const std::string a_id = a["user"]["falcon_id"];
    const std::string b_id = b["user"]["falcon_id"];

    const std::int64_t request_id = req_friend(port, a_token, b_id)["request_id"];
    ASSERT_EQ(http_request(
                  port, "POST",
                  ("/api/v1/friends/requests/" + std::to_string(request_id) +
                   "/accept")
                      .c_str(),
                  "", {bearer(b_token)})
                  .status,
              200);

    // Both sessions go idle beyond the documented 5 minute presence window.
    clock()->advance(301);
    json a_view = list_friends(port, a_token);
    ASSERT_EQ(a_view["friends"].size(), 1U);
    EXPECT_EQ(a_view["friends"][0]["falcon_id"], b_id);
    EXPECT_EQ(a_view["friends"][0]["online"], false);

    // Authenticated activity updates last_seen_at; the next friend snapshot sees it.
    (void)list_friends(port, b_token);
    a_view = list_friends(port, a_token);
    EXPECT_EQ(a_view["friends"][0]["online"], true);
}

// 请求方/被请求方动作边界：撤回后任一方查不到 pending；他人申请接受 404
TEST_F(AuthFixture, FriendWithdrawAndAcceptAuthority)
{
    const uint16_t port = accountd_port();
    const json a = register_or_login(port, email("@wa.test"), "register");
    const json b = register_or_login(port, email("@wb.test"), "register");
    const json c = register_or_login(port, email("@wc.test"), "register");
    const std::string a_token = a["access_token"];
    const std::string b_token = b["access_token"];
    const std::string c_token = c["access_token"];
    const std::string b_id = b["user"]["falcon_id"];
    const std::string c_id = c["user"]["falcon_id"];

    // a 申请 b
    const int64_t req_id = req_friend(port, a_token, b_id)["request_id"];

    // a 撤回 → 204；双方申请视图清空
    ASSERT_EQ(http_request(port, "DELETE",
                          ("/api/v1/friends/requests/" +
                           std::to_string(req_id))
                              .c_str(),
                          "", {bearer(a_token)})
                  .status,
              204);
    EXPECT_TRUE(json::parse(http_request(
                     port, "GET", "/api/v1/friends/requests", "",
                     {bearer(b_token)})
                     .body)["incoming"]
                    .empty());
    EXPECT_TRUE(json::parse(http_request(
                     port, "GET", "/api/v1/friends/requests", "",
                     {bearer(a_token)})
                     .body)["outgoing"]
                    .empty());

    // 撤回后 b 接受同一 id → 404（泛化：不存在）
    EXPECT_EQ(http_request(port, "POST",
                          ("/api/v1/friends/requests/" +
                           std::to_string(req_id) + "/accept")
                              .c_str(),
                          "", {bearer(b_token)})
                  .status,
              404);

    // a 申请 c；c 接受；b 用 a 的 id 接受 → 404（越权泛化）
    const int64_t req_c = req_friend(port, a_token, c_id)["request_id"];
    EXPECT_EQ(http_request(port, "POST",
                          ("/api/v1/friends/requests/" +
                           std::to_string(req_c) + "/accept")
                              .c_str(),
                          "", {bearer(b_token)})
                  .status,
              404);
    // c 正常接受 → 双方 version 1
    ASSERT_EQ(http_request(port, "POST",
                          ("/api/v1/friends/requests/" +
                           std::to_string(req_c) + "/accept")
                              .c_str(),
                          "", {bearer(c_token)})
                  .status,
              200);
    EXPECT_EQ(list_friends(port, c_token)["version"], 1);
    EXPECT_EQ(list_friends(port, a_token)["version"], 1);
}

// 多端同步语义：双向请求都接受后，任一端 GET /friends 看到全量，
// 解除时发起端 version 也递增（falcon_id 随机，顺序按集合断言）
TEST_F(AuthFixture, FriendListAggregatesBothDirections)
{
    const uint16_t port = accountd_port();
    const json a = register_or_login(port, email("@ga.test"), "register");
    const json b = register_or_login(port, email("@gb.test"), "register");
    const json c = register_or_login(port, email("@gc.test"), "register");
    const std::string a_token = a["access_token"];
    const std::string b_token = b["access_token"];
    const std::string c_token = c["access_token"];
    const std::string a_id = a["user"]["falcon_id"];
    const std::string b_id = b["user"]["falcon_id"];
    const std::string c_id = c["user"]["falcon_id"];

    // a→b（b 接受）与 b→c（c 接受）：b 同时是两端关系的一方
    const int64_t req_ab = req_friend(port, a_token, b_id)["request_id"];
    ASSERT_EQ(http_request(port, "POST",
                          ("/api/v1/friends/requests/" +
                           std::to_string(req_ab) + "/accept")
                              .c_str(),
                          "", {bearer(b_token)})
                  .status,
              200);
    const int64_t req_bc = req_friend(port, b_token, c_id)["request_id"];
    ASSERT_EQ(http_request(port, "POST",
                          ("/api/v1/friends/requests/" +
                           std::to_string(req_bc) + "/accept")
                              .c_str(),
                          "", {bearer(c_token)})
                  .status,
              200);

    // b 的列表：a、c 两条，version 2（falcon_id 随机，按集合断言不赌顺序）
    const json b_friends = list_friends(port, b_token);
    EXPECT_EQ(b_friends["version"], 2);
    ASSERT_EQ(b_friends["friends"].size(), 2U);
    std::vector<std::string> got;
    for (const auto& f : b_friends["friends"]) {
        got.push_back(f["falcon_id"].get<std::string>());
    }
    std::vector<std::string> want = {a_id, c_id};
    std::sort(got.begin(), got.end());
    std::sort(want.begin(), want.end());
    EXPECT_EQ(got, want);
    // 对端各自 version 1
    EXPECT_EQ(list_friends(port, a_token)["version"], 1);
    EXPECT_EQ(list_friends(port, c_token)["version"], 1);

    // b 解除 a → 双方 version 递增；b 列表只剩 c
    ASSERT_EQ(http_request(port, "DELETE",
                          ("/api/v1/friends/" + a_id).c_str(), "",
                          {bearer(b_token)})
                  .status,
              204);
    EXPECT_EQ(list_friends(port, b_token)["version"], 3);
    const json b_after = list_friends(port, b_token);
    ASSERT_EQ(b_after["friends"].size(), 1U);
    EXPECT_EQ(b_after["friends"][0]["falcon_id"], c_id);
    EXPECT_EQ(list_friends(port, a_token)["version"], 2);
    EXPECT_EQ(list_friends(port, c_token)["version"], 1);
}

} // namespace falcon::accountd::test
