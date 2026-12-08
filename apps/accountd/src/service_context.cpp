/**
 * @file service_context.cpp
 * @brief 服务装配上下文实现
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "service_context.hpp"

#include <stdexcept>

namespace falcon::accountd {

namespace {
std::unique_ptr<ServiceContext>& slot()
{
    static std::unique_ptr<ServiceContext> instance;
    return instance;
}
} // namespace

std::unique_ptr<ServiceContext> make_service_context(
    AccountdConfig config, std::shared_ptr<drogon::orm::DbClient> db,
    std::shared_ptr<Clock> clock, std::shared_ptr<MailSender> mail,
    std::unique_ptr<JwtIssuer> jwt)
{
    auto ctx = std::make_unique<ServiceContext>();
    ctx->config = std::move(config);
    ctx->db = std::move(db);
    ctx->clock = std::move(clock);
    ctx->rate_limiter = std::make_unique<RateLimiter>(*ctx->clock);
    ctx->challenges = std::make_unique<ChallengeStore>(*ctx->clock);
    ctx->mail = std::move(mail);
    ctx->jwt = std::move(jwt);
    return ctx;
}

void set_service_context(std::unique_ptr<ServiceContext> ctx)
{
    slot() = std::move(ctx);
}

ServiceContext& service_context()
{
    auto& ctx = slot();
    if (!ctx) {
        throw std::runtime_error(
            "service context not set (call set_service_context before run)");
    }
    return *ctx;
}

} // namespace falcon::accountd
