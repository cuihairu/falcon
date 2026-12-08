/**
 * @file session_controller.hpp
 * @brief 会话面（§3.2 M1）：POST /api/v1/auth/refresh（旋转 + 重放
 *        即撤销旋转链全会话）、GET /api/v1/sessions（含 current 标）、
 *        DELETE /api/v1/sessions/{id}（踢任意会话含当前）
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <drogon/HttpController.h>

#include <functional>

namespace falcon::accountd {

class SessionController
    : public drogon::HttpController<SessionController, /*AutoCreation=*/true>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(SessionController::refresh, "/api/v1/auth/refresh",
                  drogon::Post);
    ADD_METHOD_TO(SessionController::list_sessions, "/api/v1/sessions",
                  drogon::Get);
    ADD_METHOD_TO(SessionController::kick_session, "/api/v1/sessions/{id}",
                  drogon::Delete);
    METHOD_LIST_END

    void refresh(const drogon::HttpRequestPtr& req,
                 std::function<void(const drogon::HttpResponsePtr&)>&& callback);
    void list_sessions(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);
    void kick_session(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::int64_t id);
};

} // namespace falcon::accountd
