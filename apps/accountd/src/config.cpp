/**
 * @file config.cpp
 * @brief 配置加载实现（nlohmann 解析；未知键忽略——前向兼容）
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "config.hpp"

#include <nlohmann/json.hpp>

#include <fstream>
#include <stdexcept>

namespace falcon::accountd {

namespace {

using nlohmann::json;

void read_string(const json& j, const char* key, std::string& out)
{
    if (j.contains(key) && j[key].is_string()) {
        out = j[key].get<std::string>();
    }
}

void read_int(const json& j, const char* key, std::int64_t& out)
{
    if (j.contains(key) && j[key].is_number_integer()) {
        out = j[key].get<std::int64_t>();
    }
}

void read_bool(const json& j, const char* key, bool& out)
{
    if (j.contains(key) && j[key].is_boolean()) {
        out = j[key].get<bool>();
    }
}

} // namespace

AccountdConfig config_from_json(const std::string& text)
{
    AccountdConfig cfg;
    json j;
    try {
        j = json::parse(text);
    } catch (const std::exception& e) {
        throw std::runtime_error(std::string("accountd config parse: ") + e.what());
    }
    if (!j.is_object()) {
        throw std::runtime_error("accountd config: root must be object");
    }

    // listen: "host:port"（与 CLI --listen 同形）
    if (j.contains("listen") && j["listen"].is_string()) {
        const std::string spec = j["listen"].get<std::string>();
        const auto colon = spec.rfind(':');
        if (colon != std::string::npos) {
            cfg.listen_host = spec.substr(0, colon);
            cfg.listen_port =
                static_cast<std::uint16_t>(std::stoi(spec.substr(colon + 1)));
        }
    }

    if (j.contains("db") && j["db"].is_object()) {
        read_string(j["db"], "url", cfg.db_url);
    }
    if (j.contains("jwt") && j["jwt"].is_object()) {
        const json& jwt = j["jwt"];
        if (jwt.contains("algorithm") && jwt["algorithm"].is_string()) {
            const std::string alg = jwt["algorithm"].get<std::string>();
            if (alg == "rs256") {
                cfg.jwt_rs256 = true;
            } else if (alg == "hs256") {
                cfg.jwt_rs256 = false;
            } else {
                throw std::runtime_error("jwt.algorithm must be rs256|hs256");
            }
        }
        read_string(jwt, "private_key_file", cfg.jwt_private_key_file);
        read_string(jwt, "public_key_file", cfg.jwt_public_key_file);
        read_string(jwt, "hs256_secret", cfg.jwt_hs256_secret);
    }
    if (j.contains("smtp") && j["smtp"].is_object()) {
        read_string(j["smtp"], "url", cfg.smtp_url);
        read_string(j["smtp"], "from", cfg.smtp_from);
    }
    read_bool(j, "registration_open", cfg.registration_open);
    if (j.contains("verification") && j["verification"].is_object()) {
        read_int(j["verification"], "code_ttl_s", cfg.code_ttl_s);
        if (j["verification"].contains("max_attempts") &&
            j["verification"]["max_attempts"].is_number_integer()) {
            cfg.max_code_attempts =
                static_cast<int>(j["verification"]["max_attempts"].get<std::int64_t>());
        }
    }
    if (j.contains("rate_limit") && j["rate_limit"].is_object()) {
        read_int(j["rate_limit"], "code_per_email_per_hour", cfg.code_per_email_24h);
        read_int(j["rate_limit"], "code_per_ip_per_hour", cfg.code_per_ip_1h);
    }
    if (j.contains("device") && j["device"].is_object()) {
        read_int(j["device"], "bind_per_ip_per_hour", cfg.device_bind_per_ip_1h);
        read_int(j["device"], "bind_per_user_per_hour", cfg.device_bind_per_user_1h);
        read_int(j["device"], "challenge_per_ip_per_hour",
                 cfg.device_challenge_per_ip_1h);
        read_int(j["device"], "attest_per_ip_per_hour",
                 cfg.device_attest_per_ip_1h);
        read_int(j["device"], "challenge_ttl_s", cfg.challenge_ttl_s);
        read_string(j["device"], "lookup_token", cfg.device_lookup_token);
        read_int(j["device"], "lookup_per_ip_1h",
                 cfg.device_lookup_per_ip_1h);
    }
    if (j.contains("profile") && j["profile"].is_object()) {
        read_int(j["profile"], "avatar_max_bytes", cfg.avatar_max_bytes);
        std::int64_t nickname_max = cfg.nickname_max;
        read_int(j["profile"], "nickname_max", nickname_max);
        cfg.nickname_max = static_cast<int>(nickname_max);
    }
    if (j.contains("friends") && j["friends"].is_object()) {
        read_int(j["friends"], "request_per_ip_per_hour",
                 cfg.friend_request_per_ip_1h);
        read_int(j["friends"], "request_per_user_per_hour",
                 cfg.friend_request_per_user_1h);
    }
    if (j.contains("groups") && j["groups"].is_object()) {
        std::int64_t name_max = cfg.group_name_max;
        read_int(j["groups"], "name_max", name_max);
        cfg.group_name_max = static_cast<int>(name_max);
        std::int64_t max_members = cfg.group_max_members;
        read_int(j["groups"], "max_members", max_members);
        cfg.group_max_members = static_cast<int>(max_members);
    }
    return cfg;
}

AccountdConfig AccountdConfig::load_file(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        // 缺文件 = 全默认值（首启即就绪；显式给出的路径打不开也算缺）
        return AccountdConfig();
    }
    std::string text((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    return config_from_json(text);
}

void AccountdConfig::validate() const
{
    if (jwt_rs256) {
        if (jwt_private_key_file.empty() || jwt_public_key_file.empty()) {
            throw std::runtime_error(
                "jwt: rs256 requires private_key_file and public_key_file");
        }
    } else if (jwt_hs256_secret.size() < 32) {
        throw std::runtime_error("jwt: hs256 requires >= 32 byte secret");
    }
    if (code_ttl_s <= 0 || max_code_attempts <= 0) {
        throw std::runtime_error("verification: ttl and attempts must be positive");
    }
}

} // namespace falcon::accountd
