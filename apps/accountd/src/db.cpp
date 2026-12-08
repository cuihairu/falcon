/**
 * @file db.cpp
 * @brief DB 装配与幂等迁移实现
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "db.hpp"

#include <stdexcept>

namespace falcon::accountd {

std::shared_ptr<drogon::orm::DbClient> open_db(const std::string& url)
{
    if (url.rfind("postgresql://", 0) == 0 || url.rfind("postgres://", 0) == 0) {
        return drogon::orm::DbClient::newPgClient(url, 2);
    }
    return drogon::orm::DbClient::newSqlite3Client(url, 1);
}

void migrate_db(drogon::orm::DbClient& client)
{
    // sqlite3 开发方言：时间列一律 INTEGER unix 秒（应用层 Clock 注入
    // 取值，不用 now() 默认值——双方言行为一致）。DDL 锚 §2（权威形态
    // 为 PG 方言；此处列语义与 §2 一一对应）
    client.execSqlSync(
        "CREATE TABLE IF NOT EXISTS users ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  falcon_id TEXT UNIQUE NOT NULL,"
        "  email TEXT UNIQUE NOT NULL,"
        "  email_verified INTEGER NOT NULL DEFAULT 0,"
        "  nickname TEXT NOT NULL DEFAULT '',"
        "  avatar BLOB,"
        "  avatar_type TEXT,"
        "  friend_list_version INTEGER NOT NULL DEFAULT 0,"
        "  created_at INTEGER NOT NULL,"
        "  updated_at INTEGER NOT NULL)");
    client.execSqlSync(
        "CREATE TABLE IF NOT EXISTS email_verifications ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  email TEXT NOT NULL,"
        "  purpose TEXT NOT NULL,"
        "  code_hash TEXT NOT NULL,"
        "  salt TEXT NOT NULL,"
        "  attempts INTEGER NOT NULL DEFAULT 0,"
        "  expires_at INTEGER NOT NULL,"
        "  used_at INTEGER,"
        "  request_ip TEXT NOT NULL,"
        "  created_at INTEGER NOT NULL)");
    client.execSqlSync(
        "CREATE INDEX IF NOT EXISTS idx_verif_email_purpose "
        "ON email_verifications (email, purpose, created_at)");
    client.execSqlSync(
        "CREATE TABLE IF NOT EXISTS sessions ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  user_id INTEGER NOT NULL REFERENCES users(id),"
        "  refresh_hash TEXT UNIQUE NOT NULL,"
        "  device_id INTEGER,"
        "  user_agent TEXT NOT NULL DEFAULT '',"
        "  ip TEXT NOT NULL DEFAULT '',"
        "  created_at INTEGER NOT NULL,"
        "  last_seen_at INTEGER NOT NULL,"
        "  expires_at INTEGER NOT NULL,"
        "  revoked_at INTEGER,"
        "  rotated_from INTEGER REFERENCES sessions(id))");
}

} // namespace falcon::accountd
