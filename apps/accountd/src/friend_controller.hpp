/**
 * @file friend_controller.hpp
 * @brief 好友面（§3.5 M3，F17）：请求 / 接受 / 忽略 / 撤回 / 双向解除，
 *        以及按 `friend_list_version` 轮询的多端同步视图。
 *
 * 「两边共享同一关系版本」落点：接受与解除时**双方** users.friend_list_version
 * 各 +1，任一端 GET /friends 读到的 version 变化即驱动拉取全量好友列表。
 * 状态机：pending →（accept）accepted /（ignore）ignored；accepted 关系行
 * 可被任一端 DELETE /friends/{falcon_id} 双向解除。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <drogon/HttpController.h>

#include <functional>

namespace falcon::accountd {

class FriendController
    : public drogon::HttpController<FriendController, /*AutoCreation=*/true>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(FriendController::create_request, "/api/v1/friends/requests",
                  drogon::Post);
    ADD_METHOD_TO(FriendController::list_requests, "/api/v1/friends/requests",
                  drogon::Get);
    ADD_METHOD_TO(FriendController::accept_request,
                  "/api/v1/friends/requests/{id}/accept", drogon::Post);
    ADD_METHOD_TO(FriendController::ignore_request,
                  "/api/v1/friends/requests/{id}/ignore", drogon::Post);
    ADD_METHOD_TO(FriendController::withdraw_request,
                  "/api/v1/friends/requests/{id}", drogon::Delete);
    ADD_METHOD_TO(FriendController::list_friends, "/api/v1/friends", drogon::Get);
    ADD_METHOD_TO(FriendController::remove_friend, "/api/v1/friends/{falcon_id}",
                  drogon::Delete);
    METHOD_LIST_END

    // {target_falcon_id} → 201 {request_id, state:"pending"}（同 pending 幂等）
    void create_request(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);

    // → 200 {incoming:[{id, from:{falcon_id,nickname}, created_at}], outgoing:[...]}
    void list_requests(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);

    // （被邀者）pending → accepted，双方 friend_list_version +1
    void accept_request(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::int64_t id);

    // （被邀者）pending → ignored
    void ignore_request(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::int64_t id);

    // （请求方）撤回 pending 申请
    void withdraw_request(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::int64_t id);

    // → 200 {version, friends:[{falcon_id,nickname}]}
    void list_friends(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);

    // 双向解除好友关系（任一端发起，version 双 +1）
    void remove_friend(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        const std::string& falcon_id);
};

} // namespace falcon::accountd
