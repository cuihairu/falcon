/**
 * @file auth_controller.hpp
 * @brief 认证面（§3.1 M1）：POST /api/v1/auth/code、
 *        POST /api/v1/auth/verify-code、POST /api/v1/auth/logout
 *
 * 防枚举（§4）：code 请求对已知/未知邮箱响应逐字节相同 + 全路径等时延
 * 整形；邮箱存在性只在验证码验过（=邮箱控制权已证明）后才可观测。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <drogon/HttpController.h>

#include <functional>

namespace falcon::accountd {

class AuthController
    : public drogon::HttpController<AuthController, /*AutoCreation=*/true>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(AuthController::request_code, "/api/v1/auth/code",
                  drogon::Post);
    ADD_METHOD_TO(AuthController::verify_code, "/api/v1/auth/verify-code",
                  drogon::Post);
    ADD_METHOD_TO(AuthController::logout, "/api/v1/auth/logout",
                  drogon::Post);
    METHOD_LIST_END

    void request_code(const drogon::HttpRequestPtr& req,
                      std::function<void(const drogon::HttpResponsePtr&)>&& callback);
    void verify_code(const drogon::HttpRequestPtr& req,
                     std::function<void(const drogon::HttpResponsePtr&)>&& callback);
    void logout(const drogon::HttpRequestPtr& req,
                std::function<void(const drogon::HttpResponsePtr&)>&& callback);
};

} // namespace falcon::accountd
