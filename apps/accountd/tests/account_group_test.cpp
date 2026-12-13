/**
 * @file account_group_test.cpp
 * @brief M3 loopback 验收（§6 行 ACC-SRV-003）：F18 分享组服务面——
 *        邀请→active→权限版本递增；密钥轮换只覆盖 active 成员 bound
 *        设备；撤销成员/设备后取 current key 403；两组数据不可串用。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "account_auth_fixture.hpp"

#include <gtest/gtest.h>

#include <future>
#include <string>

namespace falcon::accountd::test {

namespace {

using nlohmann::json;

void make_friends(uint16_t port, const json& a, const json& b)
{
    const HttpResponse req = http_request(
        port, "POST", "/api/v1/friends/requests",
        json{{"target_falcon_id", b["user"]["falcon_id"]}}.dump(),
        {bearer(a["access_token"])});
    EXPECT_EQ(req.status, 201) << req.body;
    const int64_t id = json::parse(req.body)["request_id"];
    const HttpResponse acc = http_request(
        port, "POST",
        ("/api/v1/friends/requests/" + std::to_string(id) + "/accept").c_str(),
        "", {bearer(b["access_token"])});
    EXPECT_EQ(acc.status, 200) << acc.body;
}

json create_group(uint16_t port, const json& owner, const std::string& name)
{
    const HttpResponse resp = http_request(
        port, "POST", "/api/v1/groups", json{{"name", name}}.dump(),
        {bearer(owner["access_token"])});
    EXPECT_EQ(resp.status, 201) << resp.body;
    return json::parse(resp.body);
}

json bind_and_confirm(uint16_t port, const json& tokens, TestDeviceKey& key)
{
    const json bind = {{"falcon_id", tokens["user"]["falcon_id"]},
                       {"signing_pub", key.pub_b64url()},
                       {"x25519_pub", key.pub_b64url()},
                       {"name", "group-test-device"},
                       {"display_code", "G1B2C3"}};
    const HttpResponse bind_resp = http_request(
        port, "POST", "/api/v1/devices/bind-requests", bind.dump());
    EXPECT_EQ(bind_resp.status, 202) << bind_resp.body;
    const json bind_body = json::parse(bind_resp.body);
    const HttpResponse confirm = http_request(
        port, "POST",
        ("/api/v1/devices/" +
         std::to_string(bind_body["request_id"].get<std::int64_t>()) +
         "/confirm")
            .c_str(),
        "", {bearer(tokens["access_token"])});
    EXPECT_EQ(confirm.status, 200) << confirm.body;
    return bind_body;
}

HttpResponse invite(uint16_t port, const json& owner, int64_t group_id,
                    const std::string& falcon_id)
{
    return http_request(
        port, "POST",
        ("/api/v1/groups/" + std::to_string(group_id) + "/members").c_str(),
        json{{"falcon_id", falcon_id}}.dump(),
        {bearer(owner["access_token"])});
}

HttpResponse accept_invite(uint16_t port, const json& user, int64_t group_id)
{
    return http_request(
        port, "POST",
        ("/api/v1/groups/invitations/" + std::to_string(group_id) +
         "/accept")
            .c_str(),
        "", {bearer(user["access_token"])});
}

json groups_of(uint16_t port, const json& user)
{
    const HttpResponse resp = http_request(port, "GET", "/api/v1/groups", "",
                                           {bearer(user["access_token"])});
    EXPECT_EQ(resp.status, 200) << resp.body;
    return json::parse(resp.body);
}

const json& group_by_id(const json& list, int64_t id)
{
    for (const auto& g : list["groups"]) {
        if (g["id"].get<int64_t>() == id) {
            return g;
        }
    }
    static const json empty;
    return empty;
}

json rotation_request(std::int64_t device_id)
{
    return json{{"device_id", device_id}};
}

json wraps_request(std::int64_t leader_device_id, json wraps)
{
    return json{{"rotation_device_id", leader_device_id},
                {"wraps", std::move(wraps)}};
}

} // namespace

TEST_F(AuthFixture, GroupKeyRotationNeedsBoundRecipientsBeforeCreatingVersion)
{
    const uint16_t port = accountd_port();
    const json owner = register_or_login(port, email("@sg-no-device.test"),
                                         "register");
    const json group = create_group(port, owner, "No recipients yet");
    const std::int64_t group_id = group["id"].get<std::int64_t>();
    const std::string keys_url =
        "/api/v1/groups/" + std::to_string(group_id) + "/keys";

    const HttpResponse no_recipients = http_request(
        port, "POST", keys_url.c_str(), "", {bearer(owner["access_token"])});
    ASSERT_EQ(no_recipients.status, 409) << no_recipients.body;
    EXPECT_EQ(json::parse(no_recipients.body)["error"]["code"],
              "no_key_recipients");
    EXPECT_EQ(group_by_id(groups_of(port, owner), group_id)["key_version"], 0);

    TestDeviceKey key;
    const json bound = bind_and_confirm(port, owner, key);
    ASSERT_EQ(bound["state"], "pending");
    const HttpResponse retry = http_request(
        port, "POST", keys_url.c_str(),
        rotation_request(bound["request_id"]).dump(),
        {bearer(owner["access_token"])});
    ASSERT_EQ(retry.status, 201) << retry.body;
    EXPECT_EQ(json::parse(retry.body)["key_version"], 1);
    EXPECT_EQ(json::parse(retry.body)["recipients"].size(), 1U);
}

// 邀请→active→权限版本递增→轮换只含 active 成员 bound 设备→取 current key
// 两组数据不串用；非好友邀请被拒
TEST_F(AuthFixture, ShareGroupInviteAcceptRotateAndIsolation)
{
    const uint16_t port = accountd_port();
    const json owner =
        register_or_login(port, email("@sg-owner.test"), "register");
    const json f1 = register_or_login(port, email("@sg-f1.test"), "register");
    const json stranger =
        register_or_login(port, email("@sg-stranger.test"), "register");
    make_friends(port, owner, f1);

    const json g1 = create_group(port, owner, "家庭共享");
    const int64_t g1_id = g1["id"];
    EXPECT_EQ(g1["role"], "owner");
    EXPECT_EQ(g1["permission_version"], 1);
    EXPECT_EQ(g1["key_version"], 0);

    // 非好友可邀性 → 409 friend_state（F18 家庭场景先验）
    const HttpResponse stranger_invite =
        invite(port, owner, g1_id, stranger["user"]["falcon_id"]);
    ASSERT_EQ(stranger_invite.status, 409) << stranger_invite.body;
    EXPECT_EQ(json::parse(stranger_invite.body)["error"]["code"],
              "friend_state");
    // 不存在 falcon_id → 404
    EXPECT_EQ(invite(port, owner, g1_id, "NOPE0000").status, 404);

    // 邀请好友 → 201 invited
    const HttpResponse inv =
        invite(port, owner, g1_id, f1["user"]["falcon_id"]);
    ASSERT_EQ(inv.status, 201) << inv.body;
    EXPECT_EQ(json::parse(inv.body)["member"]["state"], "invited");
    EXPECT_EQ(json::parse(inv.body)["member"]["falcon_id"],
              f1["user"]["falcon_id"]);

    // 被邀者视角：组可见（role member，未接受前 permission_version 1）
    const json f1_list = groups_of(port, f1);
    ASSERT_EQ(f1_list["groups"].size(), 1U);
    EXPECT_EQ(f1_list["groups"][0]["id"], g1_id);
    EXPECT_EQ(f1_list["groups"][0]["role"], "member");
    EXPECT_EQ(f1_list["groups"][0]["state"], "invited");
    EXPECT_FALSE(f1_list["groups"][0].contains("members"));
    EXPECT_EQ(f1_list["groups"][0]["permission_version"], 1);
    EXPECT_EQ(f1_list["groups"][0]["key_version"], 0);

    // invited 状态取 current key → 403
    const std::string current_url =
        "/api/v1/groups/" + std::to_string(g1_id) + "/keys/current";
    EXPECT_EQ(http_request(port, "GET", current_url.c_str(), "",
                           {bearer(f1["access_token"])})
                  .status,
              403);

    // 接受 → active，permission_version +1 → 2
    const HttpResponse acc = accept_invite(port, f1, g1_id);
    ASSERT_EQ(acc.status, 200) << acc.body;
    EXPECT_EQ(json::parse(acc.body)["state"], "active");
    EXPECT_EQ(group_by_id(groups_of(port, owner), g1_id)["permission_version"],
              2);
    const json owner_roster = group_by_id(groups_of(port, owner), g1_id);
    EXPECT_EQ(owner_roster["state"], "active");
    ASSERT_EQ(owner_roster["members"].size(), 2U);
    EXPECT_EQ(owner_roster["members"][0]["state"], "active");
    // 重复接受 → 409 friend_state
    EXPECT_EQ(accept_invite(port, f1, g1_id).status, 409);

    // 非 owner 改权限 → 403；owner 全量三项 → 200 版本 3
    const std::string perms_url =
        "/api/v1/groups/" + std::to_string(g1_id) + "/permissions";
    EXPECT_EQ(http_request(port, "PUT", perms_url.c_str(),
                          json{{"files", true}}.dump(),
                          {bearer(f1["access_token"])})
                  .status,
              403);
    const HttpResponse perms = http_request(
        port, "PUT", perms_url.c_str(),
        json{{"files", true}, {"downloads", false}, {"dictionary", true}}
            .dump(),
        {bearer(owner["access_token"])});
    ASSERT_EQ(perms.status, 200) << perms.body;
    EXPECT_EQ(json::parse(perms.body)["permission_version"], 3);
    const json owner_permissions =
        group_by_id(groups_of(port, owner), g1_id)["permissions"];
    EXPECT_EQ(owner_permissions["files"], true);
    EXPECT_EQ(owner_permissions["downloads"], false);
    EXPECT_EQ(owner_permissions["dictionary"], true);
    const json member_permissions =
        group_by_id(groups_of(port, f1), g1_id)["permissions"];
    EXPECT_EQ(member_permissions, owner_permissions);
    // 非 boolean → 400
    EXPECT_EQ(http_request(port, "PUT", perms_url.c_str(),
                          json{{"files", "yes"}}.dump(),
                          {bearer(owner["access_token"])})
                  .status,
              400);

    // 绑定设备（owner + f1）
    TestDeviceKey okey;
    TestDeviceKey fkey;
    const json o_bind = bind_and_confirm(port, owner, okey);
    const json f_bind = bind_and_confirm(port, f1, fkey);
    const int64_t o_dev = o_bind["request_id"];
    const int64_t f_dev = f_bind["request_id"];

    const json roster_with_devices = group_by_id(groups_of(port, owner), g1_id);
    bool found_friend_device = false;
    for (const auto& member : roster_with_devices["members"]) {
        if (member["falcon_id"] == f1["user"]["falcon_id"]) {
            ASSERT_EQ(member["devices"].size(), 1U);
            EXPECT_FALSE(member["devices"][0]["fingerprint"].get<std::string>().empty());
            found_friend_device = true;
        }
    }
    EXPECT_TRUE(found_friend_device);

    // 轮换第一步：recipients 只有 active 成员的 bound 设备（owner+f1）
    const std::string keys_url =
        "/api/v1/groups/" + std::to_string(g1_id) + "/keys";
    const HttpResponse mk = http_request(port, "POST", keys_url.c_str(),
                                         rotation_request(o_dev).dump(),
                                         {bearer(owner["access_token"])});
    ASSERT_EQ(mk.status, 201) << mk.body;
    const json mk_body = json::parse(mk.body);
    EXPECT_EQ(mk_body["key_version"], 1);
    ASSERT_EQ(mk_body["recipients"].size(), 2U);
    EXPECT_FALSE(mk_body["recipients"][0]["x25519_pub"].get<std::string>()
                     .empty());
    // 上次客户端可能在本地保存/上传包装时中断：重复请求恢复同一 pending
    // 版本及当前 recipient 清单，不额外创建版本。
    const HttpResponse again = http_request(port, "POST", keys_url.c_str(),
                                            rotation_request(o_dev).dump(),
                                            {bearer(owner["access_token"])});
    ASSERT_EQ(again.status, 201) << again.body;
    const json resumed = json::parse(again.body);
    EXPECT_EQ(resumed["key_version"], 1);
    EXPECT_EQ(resumed["recipients"].size(), 2U);

    // 非 recipient（陌生人的设备）→ 400 invalid_request
    TestDeviceKey skey;
    const json s_bind = bind_and_confirm(port, stranger, skey);
    const std::string wrap_url = keys_url + "/1/wraps";
    const json incomplete_body = wraps_request(
        o_dev, json::array({json{{"device_id", o_dev},
                            {"wrapped_key", "PARTIAL"}}}));
    const HttpResponse incomplete = http_request(
        port, "POST", wrap_url.c_str(), incomplete_body.dump(),
        {bearer(owner["access_token"])});
    ASSERT_EQ(incomplete.status, 409) << incomplete.body;
    EXPECT_EQ(json::parse(incomplete.body)["error"]["code"],
              "incomplete_key_wraps");
    EXPECT_EQ(group_by_id(groups_of(port, owner), g1_id)["key_version"], 0);

    EXPECT_EQ(http_request(port, "POST", wrap_url.c_str(),
                          wraps_request(o_dev, json::array({{{"device_id",
                                                              s_bind["request_id"]},
                                                             {"wrapped_key", "X"}}}))
                              .dump(),
                          {bearer(owner["access_token"])})
                  .status,
              400);

    // 分发给两台设备 → distributed 2，版本生效
    const json wraps = wraps_request(
        o_dev, json::array({{{"device_id", o_dev}, {"wrapped_key", "WRAP-OWNER-1"}},
                            {{"device_id", f_dev}, {"wrapped_key", "WRAP-F1-1"}}}));
    const HttpResponse dist = http_request(port, "POST", wrap_url.c_str(),
                                           json(wraps).dump(),
                                           {bearer(owner["access_token"])});
    ASSERT_EQ(dist.status, 200) << dist.body;
    const json dist_body = json::parse(dist.body);
    EXPECT_EQ(dist_body["distributed"], 2);
    EXPECT_EQ(dist_body["effective"], true);
    EXPECT_EQ(group_by_id(groups_of(port, owner), g1_id)["key_version"], 1);

    // 各自只拿到自己 bound 设备的副本
    const HttpResponse f_cur = http_request(
        port, "GET", current_url.c_str(), "", {bearer(f1["access_token"])});
    ASSERT_EQ(f_cur.status, 200) << f_cur.body;
    const json fc = json::parse(f_cur.body);
    EXPECT_EQ(fc["key_version"], 1);
    EXPECT_EQ(fc["device_id"], f_dev);
    EXPECT_EQ(fc["wrapped_key"], "WRAP-F1-1");
    const HttpResponse o_cur = http_request(
        port, "GET", current_url.c_str(), "", {bearer(owner["access_token"])});
    ASSERT_EQ(o_cur.status, 200) << o_cur.body;
    EXPECT_EQ(json::parse(o_cur.body)["wrapped_key"], "WRAP-OWNER-1");
    EXPECT_EQ(json::parse(o_cur.body)["device_id"], o_dev);
    const std::string f_device_current =
        current_url + "?device_id=" + std::to_string(f_dev);
    const HttpResponse f_device_key = http_request(
        port, "GET", f_device_current.c_str(), "",
        {bearer(f1["access_token"])});
    ASSERT_EQ(f_device_key.status, 200) << f_device_key.body;
    EXPECT_EQ(json::parse(f_device_key.body)["wrapped_key"], "WRAP-F1-1");
    const HttpResponse foreign_device_key = http_request(
        port, "GET",
        (current_url + "?device_id=" + std::to_string(f_dev)).c_str(), "",
        {bearer(owner["access_token"])});
    EXPECT_EQ(foreign_device_key.status, 403);

    // 隔离：第二个组与第一个组互不串用
    const json g2 = create_group(port, owner, "工作共享");
    const int64_t g2_id = g2["id"];
    const std::string g2_current = "/api/v1/groups/" +
                                   std::to_string(g2_id) + "/keys/current";
    // f1 非 g2 成员 → 403
    EXPECT_EQ(http_request(port, "GET", g2_current.c_str(), "",
                           {bearer(f1["access_token"])})
                  .status,
              403);
    // g2 轮换：recipients 只有 owner 设备（f1 不是成员），与组 1 的版本独立
    const std::string g2_keys =
        "/api/v1/groups/" + std::to_string(g2_id) + "/keys";
    const HttpResponse g2_mk =
        http_request(port, "POST", g2_keys.c_str(), rotation_request(o_dev).dump(),
                     {bearer(owner["access_token"])});
    ASSERT_EQ(g2_mk.status, 201) << g2_mk.body;
    const json g2_body = json::parse(g2_mk.body);
    ASSERT_EQ(g2_body["recipients"].size(), 1U);
    EXPECT_EQ(g2_body["recipients"][0]["device_id"], o_dev);
    const HttpResponse g2_dist = http_request(
        port, "POST", (g2_keys + "/1/wraps").c_str(),
        wraps_request(o_dev, json::array({{{"device_id", o_dev},
                                           {"wrapped_key", "WRAP-G2-1"}}}))
            .dump(),
        {bearer(owner["access_token"])});
    ASSERT_EQ(g2_dist.status, 200) << g2_dist.body;
    // 组 1 的 current key 仍是自己的副本，未被组 2 覆盖
    const HttpResponse f_cur2 = http_request(
        port, "GET", current_url.c_str(), "", {bearer(f1["access_token"])});
    ASSERT_EQ(f_cur2.status, 200);
    EXPECT_EQ(json::parse(f_cur2.body)["wrapped_key"], "WRAP-F1-1");
    // owner 在组 2 拿到的是组 2 的副本
    const HttpResponse o_g2 = http_request(
        port, "GET", g2_current.c_str(), "", {bearer(owner["access_token"])});
    ASSERT_EQ(o_g2.status, 200);
    EXPECT_EQ(json::parse(o_g2.body)["wrapped_key"], "WRAP-G2-1");
}

// 撤销设备 / 移除成员后取 current key 403；下一轮换只覆盖仍有权限的设备
TEST_F(AuthFixture, ShareGroupRotationSkipsRevokedDeviceAndMember)
{
    const uint16_t port = accountd_port();
    const json owner =
        register_or_login(port, email("@rk-owner.test"), "register");
    const json f1 = register_or_login(port, email("@rk-f1.test"), "register");
    make_friends(port, owner, f1);
    const int64_t gid = create_group(port, owner, "轮换组")["id"];
    ASSERT_EQ(invite(port, owner, gid, f1["user"]["falcon_id"]).status, 201);
    ASSERT_EQ(accept_invite(port, f1, gid).status, 200);

    TestDeviceKey okey;
    TestDeviceKey fkey;
    const json o_bind = bind_and_confirm(port, owner, okey);
    const json f_bind = bind_and_confirm(port, f1, fkey);
    const int64_t o_dev = o_bind["request_id"];
    const int64_t f_dev = f_bind["request_id"];

    const std::string keys_url =
        "/api/v1/groups/" + std::to_string(gid) + "/keys";
    const std::string current_url =
        "/api/v1/groups/" + std::to_string(gid) + "/keys/current";
    ASSERT_EQ(http_request(port, "POST", keys_url.c_str(),
                           rotation_request(o_dev).dump(),
                           {bearer(owner["access_token"])})
                  .status,
              201);
    ASSERT_EQ(http_request(
                  port, "POST", (keys_url + "/1/wraps").c_str(),
                  wraps_request(o_dev, json::array({{{"device_id", o_dev},
                                               {"wrapped_key", "O-1"}},
                                              {{"device_id", f_dev},
                                               {"wrapped_key", "F-1"}}}))
                      .dump(),
                  {bearer(owner["access_token"])})
                  .status,
              200);
    ASSERT_EQ(http_request(port, "GET", current_url.c_str(), "",
                           {bearer(f1["access_token"])})
                  .status,
              200);

    // f1 撤销自己的设备 → 该设备不再有 bound 副本 → 取 current key 403
    ASSERT_EQ(http_request(
                  port, "DELETE",
                  ("/api/v1/devices/" + std::to_string(f_dev)).c_str(), "",
                  {bearer(f1["access_token"])})
                  .status,
              204);
    const HttpResponse revoked_key = http_request(
        port, "GET", current_url.c_str(), "", {bearer(f1["access_token"])});
    ASSERT_EQ(revoked_key.status, 403) << revoked_key.body;
    EXPECT_EQ(json::parse(revoked_key.body)["error"]["code"],
              "group_forbidden");

    // owner 移除 f1 → 204；permission_version 递增；非 active 取 key 403
    ASSERT_EQ(http_request(
                  port, "DELETE",
                  ("/api/v1/groups/" + std::to_string(gid) + "/members/" +
                   f1["user"]["falcon_id"].get<std::string>())
                      .c_str(),
                  "", {bearer(owner["access_token"])})
                  .status,
              204);
    EXPECT_EQ(group_by_id(groups_of(port, owner), gid)["permission_version"],
              3); // 接受 +1、移除 +1 → 从 1 到 3
    EXPECT_EQ(http_request(port, "GET", current_url.c_str(), "",
                           {bearer(f1["access_token"])})
                  .status,
              403);
    // f1 的组列表里不再有该组
    EXPECT_TRUE(groups_of(port, f1)["groups"].empty());

    // 下一轮换 recipients 只剩 owner 的设备
    const HttpResponse mk2 = http_request(port, "POST", keys_url.c_str(),
                                          rotation_request(o_dev).dump(),
                                          {bearer(owner["access_token"])});
    ASSERT_EQ(mk2.status, 201) << mk2.body;
    const json mk2_body = json::parse(mk2.body);
    EXPECT_EQ(mk2_body["key_version"], 2);
    ASSERT_EQ(mk2_body["recipients"].size(), 1U);
    EXPECT_EQ(mk2_body["recipients"][0]["device_id"], o_dev);
    ASSERT_EQ(http_request(port, "POST", (keys_url + "/2/wraps").c_str(),
                           wraps_request(o_dev, json::array({{{"device_id", o_dev},
                                                        {"wrapped_key",
                                                         "O-2"}}}))
                               .dump(),
                           {bearer(owner["access_token"])})
                  .status,
              200);
    // 被移除者仍拿不到（新版只剩 owner 设备副本）
    EXPECT_EQ(http_request(port, "GET", current_url.c_str(), "",
                           {bearer(f1["access_token"])})
                  .status,
              403);
    const HttpResponse o_cur = http_request(
        port, "GET", current_url.c_str(), "", {bearer(owner["access_token"])});
    ASSERT_EQ(o_cur.status, 200);
    EXPECT_EQ(json::parse(o_cur.body)["wrapped_key"], "O-2");
}

TEST_F(AuthFixture, ShareGroupRotationSerializesOwnerDevicesAndRecoversRevokedLeader)
{
    const uint16_t port = accountd_port();
    const json owner =
        register_or_login(port, email("@rotation-lease-owner.test"), "register");
    const int64_t gid = create_group(port, owner, "轮换租约组")["id"];

    TestDeviceKey first_key;
    TestDeviceKey second_key;
    const int64_t first_device =
        bind_and_confirm(port, owner, first_key)["request_id"];
    const int64_t second_device =
        bind_and_confirm(port, owner, second_key)["request_id"];
    const std::string keys_url =
        "/api/v1/groups/" + std::to_string(gid) + "/keys";

    const auto start_rotation = [&](int64_t device_id) {
        return http_request(port, "POST", keys_url.c_str(),
                            rotation_request(device_id).dump(),
                            {bearer(owner["access_token"])});
    };
    auto first_request = std::async(std::launch::async, start_rotation,
                                    first_device);
    auto second_request = std::async(std::launch::async, start_rotation,
                                     second_device);
    const HttpResponse first_response = first_request.get();
    const HttpResponse second_response = second_request.get();

    const HttpResponse* winner = nullptr;
    const HttpResponse* loser = nullptr;
    int64_t leader_device = 0;
    int64_t recovery_device = 0;
    if (first_response.status == 201 && second_response.status == 409) {
        winner = &first_response;
        loser = &second_response;
        leader_device = first_device;
        recovery_device = second_device;
    } else if (second_response.status == 201 && first_response.status == 409) {
        winner = &second_response;
        loser = &first_response;
        leader_device = second_device;
        recovery_device = first_device;
    } else {
        ADD_FAILURE() << "expected exactly one rotation leader; first="
                      << first_response.status << " " << first_response.body
                      << ", second=" << second_response.status << " "
                      << second_response.body;
        return;
    }
    EXPECT_EQ(json::parse(winner->body)["key_version"], 1);
    EXPECT_EQ(json::parse(loser->body)["error"]["code"],
              "key_rotation_in_progress");

    const json rejected_wraps = wraps_request(
        recovery_device,
        json::array({{{"device_id", first_device}, {"wrapped_key", "wrong-1"}},
                     {{"device_id", second_device}, {"wrapped_key", "wrong-2"}}}));
    const HttpResponse nonleader_upload = http_request(
        port, "POST", (keys_url + "/1/wraps").c_str(),
        rejected_wraps.dump(), {bearer(owner["access_token"])});
    EXPECT_EQ(nonleader_upload.status, 409) << nonleader_upload.body;
    EXPECT_EQ(json::parse(nonleader_upload.body)["error"]["code"],
              "key_rotation_leader_changed");

    const HttpResponse revoke_leader = http_request(
        port, "DELETE",
        ("/api/v1/devices/" + std::to_string(leader_device)).c_str(), "",
        {bearer(owner["access_token"])});
    ASSERT_EQ(revoke_leader.status, 204) << revoke_leader.body;

    const HttpResponse takeover = start_rotation(recovery_device);
    ASSERT_EQ(takeover.status, 201) << takeover.body;
    const json takeover_body = json::parse(takeover.body);
    EXPECT_EQ(takeover_body["key_version"], 1);
    ASSERT_EQ(takeover_body["recipients"].size(), 1U);
    EXPECT_EQ(takeover_body["recipients"][0]["device_id"], recovery_device);

    const HttpResponse complete = http_request(
        port, "POST", (keys_url + "/1/wraps").c_str(),
        wraps_request(recovery_device,
                      json::array({{{"device_id", recovery_device},
                                    {"wrapped_key", "recovered-wrap"}}}))
            .dump(),
        {bearer(owner["access_token"])});
    ASSERT_EQ(complete.status, 200) << complete.body;
    EXPECT_TRUE(json::parse(complete.body)["effective"]);
    EXPECT_EQ(group_by_id(groups_of(port, owner), gid)["key_version"], 1);
}

// 权限守卫与校验：非 owner / 移除自己 / 未知版本 / 空权限
TEST_F(AuthFixture, ShareGroupGuardsAndValidation)
{
    const uint16_t port = accountd_port();
    const json owner =
        register_or_login(port, email("@gd-owner.test"), "register");
    const json f1 = register_or_login(port, email("@gd-f1.test"), "register");
    make_friends(port, owner, f1);
    const int64_t gid = create_group(port, owner, "守卫组")["id"];
    ASSERT_EQ(invite(port, owner, gid, f1["user"]["falcon_id"]).status, 201);
    ASSERT_EQ(accept_invite(port, f1, gid).status, 200);

    // 非 owner：邀请 / 改权限 / 轮换 / 删组 一律 403
    EXPECT_EQ(invite(port, f1, gid, owner["user"]["falcon_id"]).status, 403);
    EXPECT_EQ(http_request(port, "PUT",
                          ("/api/v1/groups/" + std::to_string(gid) +
                           "/permissions")
                              .c_str(),
                          json{{"files", true}}.dump(),
                          {bearer(f1["access_token"])})
                  .status,
              403);
    EXPECT_EQ(http_request(port, "POST",
                          ("/api/v1/groups/" + std::to_string(gid) + "/keys")
                              .c_str(),
                          "", {bearer(f1["access_token"])})
                  .status,
              403);
    EXPECT_EQ(http_request(port, "DELETE",
                          ("/api/v1/groups/" + std::to_string(gid)).c_str(),
                          "", {bearer(f1["access_token"])})
                  .status,
              403);

    // owner 移除自己 → 403；移除非成员 → 404
    EXPECT_EQ(http_request(
                  port, "DELETE",
                  ("/api/v1/groups/" + std::to_string(gid) + "/members/" +
                   owner["user"]["falcon_id"].get<std::string>())
                      .c_str(),
                  "", {bearer(owner["access_token"])})
                  .status,
              403);
    EXPECT_EQ(http_request(
                  port, "DELETE",
                  ("/api/v1/groups/" + std::to_string(gid) + "/members/" +
                   "NOPE0000")
                      .c_str(),
                  "", {bearer(owner["access_token"])})
                  .status,
              404);

    // 未创建任何 key 版本 → current key 403
    EXPECT_EQ(http_request(port, "GET",
                          ("/api/v1/groups/" + std::to_string(gid) +
                           "/keys/current")
                              .c_str(),
                          "", {bearer(owner["access_token"])})
                  .status,
              403);
    // 向未知版本提交 wraps → 400
    EXPECT_EQ(http_request(
                  port, "POST",
                  ("/api/v1/groups/" + std::to_string(gid) +
                   "/keys/9/wraps")
                      .c_str(),
                  json{{"wraps", json::array()}}.dump(),
                  {bearer(owner["access_token"])})
                  .status,
              400);
    // 空权限对象 → 400
    EXPECT_EQ(http_request(port, "PUT",
                          ("/api/v1/groups/" + std::to_string(gid) +
                           "/permissions")
                              .c_str(),
                          json{{}}.dump(), {bearer(owner["access_token"])})
                  .status,
              400);
    // 空组名 → 400
    EXPECT_EQ(http_request(port, "POST", "/api/v1/groups", json{{"name", ""}}.dump(),
                           {bearer(owner["access_token"])})
                  .status,
              400);

    // owner 删组 → 204；此后组不存在 → 404
    EXPECT_EQ(http_request(port, "DELETE",
                          ("/api/v1/groups/" + std::to_string(gid)).c_str(),
                          "", {bearer(owner["access_token"])})
                  .status,
              204);
    EXPECT_EQ(http_request(port, "GET",
                          ("/api/v1/groups/" + std::to_string(gid) +
                           "/keys/current")
                              .c_str(),
                          "", {bearer(owner["access_token"])})
                  .status,
              404);
    EXPECT_TRUE(groups_of(port, owner)["groups"].empty());
    EXPECT_TRUE(groups_of(port, f1)["groups"].empty());
}

} // namespace falcon::accountd::test
