/// @file account_health_test.cpp
/// @brief M0 acceptance: GET /v1/health -> 200 {"status":"ok"}
///
/// In-process app (AccountdEnv starts/stops once, port kernel-assigned and read back);
/// raw-socket client with Connection: close, read to EOF.
/// @author Falcon Team
/// @date 2026-12-08

#include "accountd_test_harness.hpp"

#include <nlohmann/json.hpp>

using namespace falcon::accountd::test;

TEST(AccountdHealth, HealthEndpointReturnsOkJson)
{
    const uint16_t port = accountd_port();
    ASSERT_NE(port, 0);

    const HttpResponse resp = http_request(port, "GET", "/v1/health");
    ASSERT_NE(resp.status, 0) << "no HTTP response (listener down?)";
    EXPECT_EQ(resp.status, 200);

    const auto it = resp.headers.find("content-type");
    ASSERT_NE(it, resp.headers.end());
    EXPECT_NE(it->second.find("application/json"), std::string::npos)
        << "content-type: " << it->second;

    nlohmann::json body;
    ASSERT_NO_THROW(body = nlohmann::json::parse(resp.body)) << "body: " << resp.body;
    EXPECT_EQ(body, nlohmann::json({{"status", "ok"}}));
}

TEST(AccountdHealth, UnknownPathReturns404)
{
    const uint16_t port = accountd_port();
    ASSERT_NE(port, 0);

    const HttpResponse resp = http_request(port, "GET", "/v1/nope");
    ASSERT_NE(resp.status, 0);
    EXPECT_EQ(resp.status, 404);
}
