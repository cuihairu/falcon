/**
 * @file health_controller.cpp
 * @brief 健康探针实现：手写 nlohmann 序列化（A3：JSON 全链单一库，
 *        不消费 Drogon 内置 jsoncpp 助手）
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "health_controller.hpp"

#include "auth_controller.hpp"
#include "email_change_controller.hpp"
#include "device_controller.hpp"
#include "friend_controller.hpp"
#include "profile_controller.hpp"
#include "share_group_controller.hpp"
#include "session_controller.hpp"

#include <nlohmann/json.hpp>

namespace falcon::accountd {

void HealthController::health(
    const drogon::HttpRequestPtr&,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback)
{
    nlohmann::json body = {{"status", "ok"}};
    auto resp = drogon::HttpResponse::newHttpResponse();
    resp->setStatusCode(drogon::k200OK);
    resp->setContentTypeCode(drogon::CT_APPLICATION_JSON);
    resp->setBody(body.dump());
    callback(resp);
}

void force_link_controllers()
{
    // 引用成员函数即把对应翻译单元（含路由注册静态初始化）钉进链接：
    // 静态库按对象粒度取——不引用的控制器 .o 整体丢弃，路由即消失
    // （测试二进制只引用 force_link_controllers 时最先踩中；可执行文件
    // 何时被丢取决于链接序，故统一在此全部钉住）
    (void)&HealthController::health;
    (void)&AuthController::request_code;
    (void)&AuthController::verify_code;
    (void)&AuthController::logout;
    (void)&SessionController::refresh;
    (void)&SessionController::list_sessions;
    (void)&SessionController::kick_session;
    (void)&ProfileController::get_profile;
    (void)&ProfileController::put_profile;
    (void)&ProfileController::put_avatar;
    (void)&ProfileController::get_avatar;
    (void)&DeviceController::bind_request;
    (void)&DeviceController::list_devices;
    (void)&DeviceController::confirm_device;
    (void)&DeviceController::unbind_device;
    (void)&DeviceController::challenge;
    (void)&DeviceController::attest;
    (void)&EmailChangeController::request_change;
    (void)&EmailChangeController::confirm_change;
    (void)&FriendController::create_request;
    (void)&FriendController::list_requests;
    (void)&FriendController::accept_request;
    (void)&FriendController::ignore_request;
    (void)&FriendController::withdraw_request;
    (void)&FriendController::list_friends;
    (void)&FriendController::remove_friend;
    (void)&ShareGroupController::create_group;
    (void)&ShareGroupController::list_groups;
    (void)&ShareGroupController::add_member;
    (void)&ShareGroupController::accept_invitation;
    (void)&ShareGroupController::remove_member;
    (void)&ShareGroupController::put_permissions;
    (void)&ShareGroupController::create_key_version;
    (void)&ShareGroupController::distribute_wraps;
    (void)&ShareGroupController::get_current_key;
    (void)&ShareGroupController::delete_group;
}

} // namespace falcon::accountd
