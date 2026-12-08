/**
 * @file service_context.hpp
 * @brief 服务装配上下文：config + DB + 时钟 + 限频 + 邮件 + JWT 的
 *        单点注入缝。main() 与测试环境各自装配后 set_service_context；
 *        控制器（drogon AutoCreation 静态单例）经 service_context()
 *        取用——生产与测试装配共用同一批控制器代码
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include "challenge_store.hpp"
#include "clock.hpp"
#include "config.hpp"
#include "jwt.hpp"
#include "mail_sender.hpp"
#include "rate_limiter.hpp"

#include <drogon/orm/DbClient.h>

#include <memory>

namespace falcon::accountd {

struct ServiceContext
{
    AccountdConfig config;
    std::shared_ptr<drogon::orm::DbClient> db;
    std::shared_ptr<Clock> clock;
    std::unique_ptr<RateLimiter> rate_limiter;
    std::unique_ptr<ChallengeStore> challenges;
    std::shared_ptr<MailSender> mail;
    std::unique_ptr<JwtIssuer> jwt;
};

/// 装配（rate_limiter 绑定注入时钟）
std::unique_ptr<ServiceContext> make_service_context(
    AccountdConfig config, std::shared_ptr<drogon::orm::DbClient> db,
    std::shared_ptr<Clock> clock, std::shared_ptr<MailSender> mail,
    std::unique_ptr<JwtIssuer> jwt);

/// 全局注入点（drogon 控制器为静态单例，只能在启动前 set 一次；
/// 未注入即取用 = 编排错误，抛 std::runtime_error 快速失败）
void set_service_context(std::unique_ptr<ServiceContext> ctx);
ServiceContext& service_context();

} // namespace falcon::accountd
