/**
 * @file db.hpp
 * @brief DB 装配与迁移（A2：生产 PostgreSQL，开发/CI 回落 sqlite3；
 *        §5 scheme 识别方言，启动时幂等建表——首启即就绪）
 *
 * M1 表集：users / email_verifications / sessions（§2）；M2/M3 表随
 * 分期追加。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <drogon/orm/DbClient.h>

#include <memory>
#include <string>
#include <utility>

namespace falcon::accountd {

/// url scheme 分派：postgresql:// → PG；其余按 sqlite3 文件路径
std::shared_ptr<drogon::orm::DbClient> open_db(const std::string& url);

/// 幂等迁移（CREATE TABLE IF NOT EXISTS；sqlite3 开发方言）
void migrate_db(drogon::orm::DbClient& client);

} // namespace falcon::accountd
