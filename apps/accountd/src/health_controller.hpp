/**
 * @file health_controller.hpp
 * @brief falcon-accountd 健康探针端点（M0 骨架，§6）
 *
 * GET /v1/health → 200 {"status":"ok"}；无鉴权、无 DB 依赖——
 * 编排面（compose/反代）的存活判定用。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <drogon/HttpController.h>

#include <functional>

namespace falcon::accountd {

class HealthController
    : public drogon::HttpController<HealthController, /*AutoCreation=*/true>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(HealthController::health, "/v1/health", drogon::Get);
    METHOD_LIST_END

    void health(const drogon::HttpRequestPtr& req,
                std::function<void(const drogon::HttpResponsePtr&)>&& callback);
};

/// 链接强制点：路由注册是控制器对象内的静态初始化，静态库按对象粒度
/// 取内容——不引用本 .o 时整个控制器（含路由表）被链接器丢弃，请求
/// 404。main() 与测试环境 SetUp 都要调用
void force_link_controllers();

} // namespace falcon::accountd
