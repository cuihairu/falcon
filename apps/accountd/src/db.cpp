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
    // Sqlite dialect — connInfo contract (drogon 1.9.x): newSqlite3Client's
    // arg is NOT a path or a URI, it is a KEY=VALUE conn string parsed by
    // DbConnection::parseConnString, which only emits `filename`. A bare
    // filename (any path, absolute or relative) parses to zero keys, so
    // Sqlite3Connection::init() gets an empty filename and sqlite3_open("")
    // gives a shared in-memory DB: every query succeeds, nothing ever touches
    // disk, and db.url is silently ignored (ACC-SRV-002 caught this on Linux;
    // the earlier "URI is required" note was mis-diagnosed — it is the
    // filename= key, not ?mode=... URI syntax, that matters).
    //
    // Parser hazard, so the contract is stated here rather than in the config
    // file: a backslash starts an escape in this grammar, so a Windows path
    // written as `filename=C:\Users\...` loses every separator and opens
    // "C:Users..."; spaces and single quotes terminate the unquoted value, so
    // Program Files paths must be single-quoted. Forward slashes need no
    // quoting — sqlite3_open and the Win32 layer both accept them — which is
    // why the recommended Windows db.url is forward-slashed, unquoted.
    //
    // Persisting form: filename=<path>. In-memory dev use: filename=:memory:.
    std::string conn_info = url;
    if (conn_info.rfind("filename=", 0) != 0) {
        conn_info = "filename=" + conn_info;
    }
    return drogon::orm::DbClient::newSqlite3Client(conn_info, 1);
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
    // M3（§2）：好友关系 + 分享组（F17/F18）。users.friend_list_version
    // 已在建表语句中（F17「两边共享同一关系版本」）。
    client.execSqlSync(
        "CREATE TABLE IF NOT EXISTS friendships ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  requester_id INTEGER NOT NULL REFERENCES users(id),"
        "  addressee_id INTEGER NOT NULL REFERENCES users(id),"
        "  status TEXT NOT NULL,"  // pending | accepted | ignored
        "  version INTEGER NOT NULL DEFAULT 0,"
        "  created_at INTEGER NOT NULL,"
        "  updated_at INTEGER NOT NULL,"
        "  UNIQUE (requester_id, addressee_id))");
    client.execSqlSync(
        "CREATE TABLE IF NOT EXISTS share_groups ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  name TEXT NOT NULL,"
        "  owner_id INTEGER NOT NULL REFERENCES users(id),"
        "  permission_version INTEGER NOT NULL DEFAULT 1,"  // 成员/权限变更 +1
        "  key_version INTEGER NOT NULL DEFAULT 0,"         // 当前组密钥版本
        "  created_at INTEGER NOT NULL)");
    client.execSqlSync(
        "CREATE TABLE IF NOT EXISTS group_members ("
        "  group_id INTEGER NOT NULL REFERENCES share_groups(id),"
        "  user_id INTEGER NOT NULL REFERENCES users(id),"
        "  role TEXT NOT NULL,"         // owner | member
        "  state TEXT NOT NULL,"        // invited | active | revoked
        "  key_version_seen INTEGER NOT NULL DEFAULT 0,"
        "  updated_at INTEGER NOT NULL,"
        "  PRIMARY KEY (group_id, user_id))");
    // F18：每种共享数据单独授权（kind 与原型三项对齐）
    client.execSqlSync(
        "CREATE TABLE IF NOT EXISTS group_permissions ("
        "  group_id INTEGER NOT NULL REFERENCES share_groups(id),"
        "  kind TEXT NOT NULL,"         // files | downloads | dictionary
        "  allowed INTEGER NOT NULL DEFAULT 0,"
        "  PRIMARY KEY (group_id, kind))");
    // 密钥轮换版本化（F18）：版本号单调递增，服务端只记版本不记明文
    client.execSqlSync(
        "CREATE TABLE IF NOT EXISTS group_keys ("
        "  group_id INTEGER NOT NULL REFERENCES share_groups(id),"
        "  key_version INTEGER NOT NULL,"
        "  created_by INTEGER NOT NULL REFERENCES users(id),"
        "  created_at INTEGER NOT NULL,"
        "  PRIMARY KEY (group_id, key_version))");
    // A10：服务端只存密文（wrapped_key 为 hex 文本，与 avatar/公钥同因：
    // sqlite3 绑定器无 BLOB 方言对等保证，hex 字节级无损）
    client.execSqlSync(
        "CREATE TABLE IF NOT EXISTS group_key_wraps ("
        "  group_id INTEGER NOT NULL,"
        "  key_version INTEGER NOT NULL,"
        "  device_id INTEGER NOT NULL REFERENCES devices(id),"
        "  wrapped_key TEXT NOT NULL,"
        "  PRIMARY KEY (group_id, key_version, device_id))");
    // A pending group-key epoch belongs to one bound owner device. This lease
    // serializes competing owner devices and can be claimed by another bound
    // owner device after the previous leader is revoked.
    client.execSqlSync(
        "CREATE TABLE IF NOT EXISTS group_key_rotation_leases ("
        "  group_id INTEGER NOT NULL,"
        "  key_version INTEGER NOT NULL,"
        "  device_id INTEGER NOT NULL REFERENCES devices(id),"
        "  created_at INTEGER NOT NULL,"
        "  PRIMARY KEY (group_id, key_version),"
        "  FOREIGN KEY (group_id, key_version)"
        "    REFERENCES group_keys(group_id, key_version))");
}

} // namespace falcon::accountd
