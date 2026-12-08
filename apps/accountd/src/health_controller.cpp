/**
 * @file health_controller.cpp
 * @brief 健康探针实现：手写 nlohmann 序列化（A3：JSON 全链单一库，
 *        不消费 Drogon 内置 jsoncpp 助手）
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "health_controller.hpp"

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
    // 引用成员函数即把本翻译单元（含路由注册静态初始化）钉进链接
    (void)&HealthController::health;
}

} // namespace falcon::accountd
