/**
 * @file profile_controller.hpp
 * @brief 资料面（§3.4 M2）：昵称读写 + 头像上传/读取（ETag/304）。
 *        F16 权威数据面：客户端可缓存供离线展示，服务端不做推送——
 *        登录/前台拉取比对即可。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <drogon/HttpController.h>

#include <functional>

namespace falcon::accountd {

class ProfileController
    : public drogon::HttpController<ProfileController, /*AutoCreation=*/true>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(ProfileController::get_profile, "/api/v1/profile",
                  drogon::Get);
    ADD_METHOD_TO(ProfileController::put_profile, "/api/v1/profile",
                  drogon::Put);
    ADD_METHOD_TO(ProfileController::put_avatar, "/api/v1/profile/avatar",
                  drogon::Put);
    ADD_METHOD_TO(ProfileController::get_avatar, "/api/v1/profile/avatar",
                  drogon::Get);
    METHOD_LIST_END

    void get_profile(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);
    // {nickname}（≤ nickname_max）→ 200 {nickname}
    void put_profile(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);
    // 原始图片字节（Content-Type 限 png/jpeg/webp，≤ avatar_max_bytes）
    void put_avatar(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);
    // 字节回放；ETag = sha256(avatar)，If-None-Match 命中回 304
    void get_avatar(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);
};

} // namespace falcon::accountd