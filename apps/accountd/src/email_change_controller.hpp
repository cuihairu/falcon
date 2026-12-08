/**
 * @file email_change_controller.hpp
 * @brief 换邮箱（§3.1 M2）：两步确认——原邮箱验过才向新邮箱发码，
 *        新邮箱验过才落库。falcon_id / 昵称 / 头像 / 设备不变（F16）。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <drogon/HttpController.h>

#include <functional>

namespace falcon::accountd {

class EmailChangeController
    : public drogon::HttpController<EmailChangeController,
                                     /*AutoCreation=*/true>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(EmailChangeController::request_change,
                  "/api/v1/auth/email-change/request", drogon::Post);
    ADD_METHOD_TO(EmailChangeController::confirm_change,
                  "/api/v1/auth/email-change/confirm", drogon::Post);
    METHOD_LIST_END

    /// {new_email} → 202 {"sent": true}（码发往**原**邮箱）
    void request_change(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);

    /// {old_code[, new_code]}：缺 new_code = 原邮箱已验，改向新邮箱发码
    /// 回 202；带 new_code = 最终落库回 200 {falcon_id, email}
    void confirm_change(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);
};

} // namespace falcon::accountd
