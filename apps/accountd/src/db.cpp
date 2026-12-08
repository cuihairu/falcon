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
    // sqlite3 分支实测口径（libdrogon 1.9.11）：newSqlite3Client 认 URI，
    // 裸文件名会被静默当成进程内共享 :memory: —— 查询全绿但磁盘不产生文件、
    // 重启即丢、配置的 db.url 形同虚设。故开发/CI 走本分支时只把它当
    // 进程内句柄标识，跨重启持久化必须用 postgresql://（ACC-SRV-007 的
    // Windows 腿尤其别踩）。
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
    // §2 devices；sqlite 方言偏差：signing_pub/x25519_pub 在 PG 为 BYTEA，
    // 此处以 hex 文本承载（sqlite3 绑定器无 BLOB 方言对等保证，hex 字节级
    // 无损且双方言同形；fingerprint 查找不依赖该列）。display_code 为
    // §3.3 pending 列表所需的呈现码，§2 列清单未列，补入
    client.execSqlSync(
        "CREATE TABLE IF NOT EXISTS devices ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  user_id INTEGER NOT NULL REFERENCES users(id),"
        "  signing_pub TEXT NOT NULL,"
        "  x25519_pub TEXT NOT NULL,"
        "  fingerprint TEXT NOT NULL,"
        "  name TEXT NOT NULL DEFAULT '',"
        "  display_code TEXT NOT NULL DEFAULT '',"
        "  state TEXT NOT NULL DEFAULT 'pending',"
        "  requested_ip TEXT NOT NULL DEFAULT '',"
        "  created_at INTEGER NOT NULL,"
        "  confirmed_at INTEGER,"
        "  UNIQUE (user_id, fingerprint))");
    // 换邮箱进行中的目标邮箱（§3.1 两步确认的服务端记忆；user_id 主键
    // = 每账号同时只有一个进行中的换绑）
    client.execSqlSync(
        "CREATE TABLE IF NOT EXISTS email_changes ("
        "  user_id INTEGER PRIMARY KEY,"
        "  target_email TEXT NOT NULL,"
        "  created_at INTEGER NOT NULL)");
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
