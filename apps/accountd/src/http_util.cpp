/**
 * @file http_util.cpp
 * @brief HTTP 面小件实现
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "http_util.hpp"

#include <cctype>

namespace falcon::accountd {

drogon::HttpResponsePtr json_response(drogon::HttpStatusCode status,
                                      const nlohmann::json& body)
{
    auto resp = drogon::HttpResponse::newHttpResponse();
    resp->setStatusCode(status);
    resp->setContentTypeCode(drogon::CT_APPLICATION_JSON);
    resp->setBody(body.dump());
    return resp;
}

drogon::HttpResponsePtr error_response(drogon::HttpStatusCode status,
                                       const std::string& code,
                                       const std::string& message,
                                       std::int64_t retry_after_s)
{
    nlohmann::json err = {{"error", {{"code", code}, {"message", message}}}};
    auto resp = json_response(status, err);
    if (retry_after_s >= 0) {
        resp->addHeader("Retry-After", std::to_string(retry_after_s));
    }
    return resp;
}

drogon::HttpResponsePtr no_content_response()
{
    auto resp = drogon::HttpResponse::newHttpResponse();
    resp->setStatusCode(drogon::k204NoContent);
    return resp;
}

std::optional<nlohmann::json> parse_json_body(const drogon::HttpRequestPtr& req)
{
    if (req->getBody().size() > 64 * 1024) {
        return std::nullopt;
    }
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(req->getBody());
    } catch (const std::exception&) {
        return std::nullopt;
    }
    if (!j.is_object()) {
        return std::nullopt;
    }
    return j;
}

std::string normalize_email(const std::string& email)
{
    std::string out;
    out.reserve(email.size());
    size_t begin = 0;
    size_t end = email.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(email[begin]))) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(email[end - 1]))) {
        --end;
    }
    for (size_t i = begin; i < end; ++i) {
        unsigned char c = static_cast<unsigned char>(email[i]);
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool is_plausible_email(const std::string& email)
{
    if (email.empty() || email.size() > 254) {
        return false;
    }
    const auto at = email.find('@');
    if (at == std::string::npos || at == 0 || at + 1 >= email.size()) {
        return false;
    }
    for (unsigned char c : email) {
        if (std::isspace(c) || c == '\0') {
            return false;
        }
    }
    return true;
}

std::string bearer_token_of(const drogon::HttpRequestPtr& req)
{
    const std::string auth = req->getHeader("Authorization");
    const std::string prefix = "Bearer ";
    if (auth.size() <= prefix.size() ||
        auth.compare(0, prefix.size(), prefix) != 0) {
        return {};
    }
    return auth.substr(prefix.size());
}

std::string client_ip_of(const drogon::HttpRequestPtr& req)
{
    return req->peerAddr().toIp();
}

} // namespace falcon::accountd
