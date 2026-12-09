/**
 * @file config.hpp
 * @brief accountd.json 配置面（§5：CLI > 文件 > 默认值，daemon.json
 *        既有约定）。scheme 识别 DB 方言：postgresql:// → PG；其余按
 *        sqlite3 文件路径
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <cstdint>
#include <string>

namespace falcon::accountd {

struct AccountdConfig
{
    // 监听（默认只听回环——TLS 交给反代）
    std::string listen_host = "127.0.0.1";
    std::uint16_t listen_port = 8340;

    // DB（§5：scheme 识别方言）
    // DB dialect by scheme: postgresql:// / postgres:// → PostgreSQL
    // (authoritative DDL); anything else → the sqlite3 dev/test dialect.
    // sqlite3 note: open_db() passes this value to
    // DbClient::newSqlite3Client(), whose arg is a connInfo KEY=VALUE string,
    // not a path — see open_db() in db.cpp for the exact contract and the
    // Windows path hazards it implies (forward slashes, no quoting needed).
    std::string db_url = "accountd.db";

    // JWT（A4：默认 RS256；密钥 PEM 文件）
    bool jwt_rs256 = true;
    std::string jwt_private_key_file;  // rs256 必填，0600
    std::string jwt_public_key_file;   // rs256 必填
    std::string jwt_hs256_secret;      // hs256 必填（>= 32 字节）

    // 邮件（A5：smtps:// URL；测试面注入假件不走此配置）
    std::string smtp_url;
    std::string smtp_from;

    // 公网注册默认关（A7）
    bool registration_open = false;

    // 验证码（§4：6 位、TTL 10 分钟、5 次失败作废）
    std::int64_t code_ttl_s = 600;
    int max_code_attempts = 5;

    // 会话
    std::int64_t access_ttl_s = 900;         // access 15 min
    std::int64_t refresh_ttl_s = 30 * 86400; // refresh 绝对寿命 30 天

    // 限频（§4）
    std::int64_t code_per_email_60s = 1;          // 每邮箱 1 次/60s
    std::int64_t code_per_email_24h = 5;          // 每邮箱 5 次/24h
    std::int64_t code_per_ip_1h = 10;             // 每 IP 10 次/h
    std::int64_t verify_per_ip_1h = 30;           // verify 每 IP 30 次/h

    // 设备面（§3.3：bind-requests 每 IP 与每账号各 5 次/h）
    std::int64_t device_bind_per_ip_1h = 5;
    std::int64_t device_bind_per_user_1h = 5;
    // 挑战/认证是签名爆破面（错签零成本试探），按 IP 独立限频——
    // §4 未给这两条数值，取与 verify 同量级的 30/h 并写入配置面
    std::int64_t device_challenge_per_ip_1h = 30;
    std::int64_t device_attest_per_ip_1h = 30;
    std::int64_t challenge_ttl_s = 60;            // 挑战有效期
    // 服务间 lookup（ACC-SRV-006）：daemon 强身份门按指纹查归属。
    // 令牌为空 = 关闭（一律 403，不服务未显式授权的部署）；按来源 IP 限频。
    // 限频超限回 429（daemon 侧视为无结论，不缓存）
    std::string device_lookup_token;
    std::int64_t device_lookup_per_ip_1h = 600;
    std::int64_t avatar_max_bytes = 262144;      // 头像 256KB（§3.4）
    int nickname_max = 64;                       // 昵称 64 字符（§3.4）

    // 好友面（§3.5 F17）：§4 未给这两条数值，取与设备面同量级的
    // 实现级默认并写入配置面
    std::int64_t friend_request_per_ip_1h = 30;
    std::int64_t friend_request_per_user_1h = 20;
    // 分享组面（§3.6）：§4 未给数值，取与资料面同量级的实现级默认
    int group_name_max = 64;                     // 组名上限
    int group_max_members = 100;                // 成员上限

    /// 从 JSON 文件加载（缺失文件按全默认值——首启即就绪）
    static AccountdConfig load_file(const std::string& path);

    /// 深度校验（rs256 密钥文件/hs256 secret 等互斥必填面）
    void validate() const;
};

/// 从 nlohmann json 对象读配置段（CLI 覆盖在 load_file 之后由 main 应用）
AccountdConfig config_from_json(const std::string& text);

} // namespace falcon::accountd
