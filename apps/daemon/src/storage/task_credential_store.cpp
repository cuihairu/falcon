/**
 * @file task_credential_store.cpp
 * @brief Controlled credential store implementation (ARCH-022)
 */

#include "task_credential_store.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <random>
#include <sstream>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace falcon::daemon {

namespace {
constexpr const char* CREATE_CREDENTIALS_TABLE = R"sql(
CREATE TABLE IF NOT EXISTS credentials (
    ref TEXT PRIMARY KEY,
    kind TEXT NOT NULL,
    owner TEXT NOT NULL,
    value TEXT NOT NULL,
    created_at INTEGER NOT NULL
);
)sql";

std::string lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

const std::array<const char*, 11>& sensitive_headers() {
    static const std::array<const char*, 11> names{
        "authorization", "proxy-authorization", "cookie", "set-cookie",
        "x-api-key", "api-key", "x-auth-token", "x-access-token",
        "authentication", "www-authenticate", "proxy-authenticate"};
    return names;
}
} // namespace

bool TaskCredentialStore::is_ref(const std::string& value) {
    return value.rfind(kRefPrefix, 0) == 0 && value.size() > std::strlen(kRefPrefix);
}

bool TaskCredentialStore::is_sensitive_header(const std::string& name) {
    const auto lowered = lower_copy(name);
    for (const char* candidate : sensitive_headers()) {
        if (lowered == candidate) return true;
    }
    return false;
}

TaskCredentialStore::TaskCredentialStore(std::string path)
    : path_(std::move(path)) {}

TaskCredentialStore::~TaskCredentialStore() {
    close();
}

void TaskCredentialStore::close() {
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

bool TaskCredentialStore::initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (path_.empty()) return true;  // in-memory store is ready immediately
    if (db_) return true;

    if (sqlite3_open_v2(path_.c_str(), &db_,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        close();
        return false;
    }
    // No WAL/SHM sidecars: they could carry plaintext secrets outside the
    // owner-only file.
    sqlite3_exec(db_, "PRAGMA journal_mode=DELETE;", nullptr, nullptr, nullptr);
#ifndef _WIN32
    ::chmod(path_.c_str(), 0600);
#endif
    char* err = nullptr;
    if (sqlite3_exec(db_, CREATE_CREDENTIALS_TABLE, nullptr, nullptr, &err) != SQLITE_OK) {
        sqlite3_free(err);
        close();
        return false;
    }
    return true;
}

bool TaskCredentialStore::is_ready() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return path_.empty() || db_ != nullptr;
}

std::string TaskCredentialStore::make_ref() const {
    static std::mutex rng_mutex;
    static std::mt19937_64 rng = [] {
        std::random_device rd;
        std::seed_seq seq{rd(), rd(),
            static_cast<unsigned>(std::chrono::steady_clock::now().time_since_epoch().count()),
            static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(&rng_mutex))};
        return std::mt19937_64(seq);
    }();
    std::uint64_t hi = 0, lo = 0;
    {
        std::lock_guard<std::mutex> lock(rng_mutex);
        hi = rng();
        lo = rng();
    }
    std::ostringstream oss;
    oss << kRefPrefix << std::hex << std::nouppercase << std::setfill('0')
        << std::setw(16) << hi << std::setw(16) << lo;
    return oss.str();
}

std::string TaskCredentialStore::store(const std::string& kind,
                                       const std::string& owner,
                                       const std::string& value) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (path_.empty() || db_) {
        for (int attempt = 0; attempt < 8; ++attempt) {
            const auto ref = make_ref();
            if (path_.empty()) {
                if (memory_.count(ref)) continue;
                memory_.emplace(ref, value);
                return ref;
            }
            sqlite3_stmt* stmt = nullptr;
            if (sqlite3_prepare_v2(db_,
                    "INSERT INTO credentials(ref,kind,owner,value,created_at) "
                    "VALUES(?,?,?,?,?);", -1, &stmt, nullptr) != SQLITE_OK) {
                return {};
            }
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            sqlite3_bind_text(stmt, 1, ref.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, kind.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, owner.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 4, value.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(stmt, 5, now);
            const int rc = sqlite3_step(stmt);
            sqlite3_finalize(stmt);
            if (rc == SQLITE_DONE) return ref;
            if (rc == SQLITE_CONSTRAINT) continue;  // negligible ref collision
            return {};
        }
    }
    return {};
}

std::optional<std::string> TaskCredentialStore::load(const std::string& ref) const {
    if (!is_ref(ref)) return std::nullopt;
    std::lock_guard<std::mutex> lock(mutex_);
    if (path_.empty()) {
        const auto it = memory_.find(ref);
        if (it == memory_.end()) return std::nullopt;
        return it->second;
    }
    if (!db_) return std::nullopt;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT value FROM credentials WHERE ref=?;", -1,
                           &stmt, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_bind_text(stmt, 1, ref.c_str(), -1, SQLITE_TRANSIENT);
    std::optional<std::string> result;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        if (text) result = std::string(text, static_cast<std::size_t>(sqlite3_column_bytes(stmt, 0)));
        else result = std::string();
    }
    sqlite3_finalize(stmt);
    return result;
}

bool TaskCredentialStore::erase(const std::string& ref) {
    if (!is_ref(ref)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (path_.empty()) return memory_.erase(ref) != 0;
    if (!db_) return false;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM credentials WHERE ref=?;", -1,
                           &stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, ref.c_str(), -1, SQLITE_TRANSIENT);
    const int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE && sqlite3_changes(db_) > 0;
}

std::size_t TaskCredentialStore::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (path_.empty()) return memory_.size();
    if (!db_) return 0;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT COUNT(*) FROM credentials;", -1,
                           &stmt, nullptr) != SQLITE_OK) {
        return 0;
    }
    std::size_t count = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        count = static_cast<std::size_t>(sqlite3_column_int64(stmt, 0));
    }
    sqlite3_finalize(stmt);
    return count;
}

} // namespace falcon::daemon
