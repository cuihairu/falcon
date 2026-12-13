/**
 * @file share_group_controller.hpp
 * @brief 分享组面（§3.6 M3，F18）：成员邀请/接受/撤销、每类数据权限、
 *        组密钥版本化轮换与按设备分发。
 *
 * 服务端只搬密文（A10）：明文组密钥从不入服务端。轮换两段式——
 * POST /keys 生成版本号并给出 recipients（只含 active 成员的 bound
 * 设备），POST /keys/{version}/wraps 收齐逐设备密文后该版本才生效；
 * revoked 成员/设备的 bound 之外的副本不存在 → 取 current key 403。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <drogon/HttpController.h>

#include <cstdint>
#include <functional>

namespace falcon::accountd {

class ShareGroupController
    : public drogon::HttpController<ShareGroupController, /*AutoCreation=*/true>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(ShareGroupController::create_group, "/api/v1/groups",
                  drogon::Post);
    ADD_METHOD_TO(ShareGroupController::list_groups, "/api/v1/groups",
                  drogon::Get);
    ADD_METHOD_TO(ShareGroupController::add_member,
                  "/api/v1/groups/{id}/members", drogon::Post);
    ADD_METHOD_TO(ShareGroupController::accept_invitation,
                  "/api/v1/groups/invitations/{id}/accept", drogon::Post);
    ADD_METHOD_TO(ShareGroupController::remove_member,
                  "/api/v1/groups/{id}/members/{falcon_id}", drogon::Delete);
    ADD_METHOD_TO(ShareGroupController::put_permissions,
                  "/api/v1/groups/{id}/permissions", drogon::Put);
    ADD_METHOD_TO(ShareGroupController::create_key_version,
                  "/api/v1/groups/{id}/keys", drogon::Post);
    ADD_METHOD_TO(ShareGroupController::distribute_wraps,
                  "/api/v1/groups/{id}/keys/{version}/wraps", drogon::Post);
    ADD_METHOD_TO(ShareGroupController::get_current_key,
                  "/api/v1/groups/{id}/keys/current", drogon::Get);
    ADD_METHOD_TO(ShareGroupController::delete_group, "/api/v1/groups/{id}",
                  drogon::Delete);
    METHOD_LIST_END

    // {name} → 201 {id,name,role:"owner",permission_version:1,key_version:0}
    void create_group(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);

    // → 200 groups include own invited/active state; owner/active members also
    // receive the active/invited roster and each member's bound devices.
    void list_groups(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);

    // （owner）{falcon_id} → 201 {member:{falcon_id,state:"invited"}}；目标须为好友
    void add_member(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::int64_t id);

    // （被邀者）→ 200 {state:"active"}；permission_version +1
    void accept_invitation(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::int64_t id);

    // （owner）→ 204；state='revoked' + permission_version +1
    void remove_member(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::int64_t id, const std::string& falcon_id);

    // （owner）{files,downloads,dictionary} → 200 {permission_version}
    void put_permissions(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::int64_t id);

    // （owner，带本机 bound device_id，轮换第一步）→ 201 {key_version, recipients}
    void create_key_version(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::int64_t id);

    // （leader owner device）{rotation_device_id, wraps:[{device_id,wrapped_key}]}
    void distribute_wraps(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::int64_t id, std::int64_t version);

    // （成员）→ 200 {key_version,wrapped_key} 或 403 group_forbidden
    void get_current_key(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::int64_t id);

    // （owner）→ 204
    void delete_group(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::int64_t id);
};

} // namespace falcon::accountd
