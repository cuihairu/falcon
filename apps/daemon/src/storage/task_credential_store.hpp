/**
 * @file task_credential_store.hpp
 * @brief Controlled credential store for daemon task options (ARCH-022)
 *
 * Task rows only persist opaque `cred:...` references. Secrets themselves are
 * kept in a separate owner-only SQLite store (or a process-local map for
 * in-memory task databases), never in `tasks.options_json`.
 */

#pragma once

#include <cstddef>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>

struct sqlite3;

namespace falcon::daemon {

/// Raised when an option references a credential that is missing or revoked.
/// The RPC layer maps it to a structured, recoverable error instead of
/// silently continuing with empty credentials.
class MissingTaskCredential : public std::runtime_error {
public:
    MissingTaskCredential(std::string ref, std::string field)
        : std::runtime_error("Missing task credential reference " + ref +
                             " for " + field),
          ref_(std::move(ref)), field_(std::move(field)) {}

    const std::string& ref() const noexcept { return ref_; }
    const std::string& field() const noexcept { return field_; }

private:
    std::string ref_;
    std::string field_;
};

class TaskCredentialStore {
public:
    static constexpr const char* kProxyPasswordRefField = "proxy_password_ref";
    static constexpr const char* kHeaderRefsField = "header_refs";
    static constexpr const char* kRefPrefix = "cred:";

    static bool is_ref(const std::string& value);
    /// True for request headers that carry authorization/session material.
    static bool is_sensitive_header(const std::string& name);

    /// Empty path uses an in-process store (used for `:memory:` task DBs).
    explicit TaskCredentialStore(std::string path = {});
    ~TaskCredentialStore();

    TaskCredentialStore(const TaskCredentialStore&) = delete;
    TaskCredentialStore& operator=(const TaskCredentialStore&) = delete;

    bool initialize();
    bool is_ready() const;
    const std::string& path() const noexcept { return path_; }

    /// Persist `value` and return its opaque reference, or an empty string on
    /// storage failure.
    std::string store(const std::string& kind, const std::string& owner,
                      const std::string& value);
    std::optional<std::string> load(const std::string& ref) const;
    bool erase(const std::string& ref);
    std::size_t size() const;
    void close();

private:
    std::string make_ref() const;

    std::string path_;
    mutable std::mutex mutex_;
    sqlite3* db_ = nullptr;
    std::unordered_map<std::string, std::string> memory_;
};

} // namespace falcon::daemon
