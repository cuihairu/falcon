/**
 * @file config.cpp
 * @brief daemon.json 配置文件加载实现
 * @author Falcon Team
 * @date 2026-09-12
 */

#include "daemon/config.hpp"

#include "rpc/json_rpc_server.hpp"

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <utility>
#include <vector>

namespace falcon::daemon {

namespace {

namespace fs = std::filesystem;

/// 读取整段对象节点里的键值。键不存在时不动目标，类型不符时报错。
template <typename T>
bool read_key(const nlohmann::json& section, const char* key, T& target,
              std::string& error) {
    if (!section.contains(key)) return true;
    try {
        target = section.at(key).get<T>();
    } catch (const std::exception&) {
        error = std::string("invalid type for key '") + key + "'";
        return false;
    }
    return true;
}

/// 路径型键：读取后展开 "~/" 前缀
bool read_path_key(const nlohmann::json& section, const char* key,
                   std::string& target, std::string& error) {
    if (!read_key(section, key, target, error)) return false;
    target = expand_home_path(target);
    return true;
}

/// 节内未知键收集为告警（拼错键名不静默）
void warn_unknown_keys(const nlohmann::json& section,
                       std::initializer_list<const char*> known_keys,
                       const std::string& section_name,
                       std::vector<std::string>& warnings) {
    for (auto it = section.begin(); it != section.end(); ++it) {
        bool known = false;
        for (const char* key : known_keys) {
            if (it.key() == key) {
                known = true;
                break;
            }
        }
        if (!known) {
            warnings.push_back("unknown key in '" + section_name +
                               "' section: " + it.key());
        }
    }
}

} // namespace

std::string expand_home_path(const std::string& path) {
    if (path.rfind("~/", 0) != 0) return path;
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
    char buf[MAX_PATH];
    const DWORD n = GetEnvironmentVariableA("USERPROFILE", buf, MAX_PATH);
    const std::string home_str = n > 0 ? std::string(buf, n) : std::string();
#else
    const char* home = std::getenv("HOME");
    const std::string home_str = home ? home : std::string();
#endif
    if (home_str.empty()) return path;
    return home_str + path.substr(1);  // 保留 "~/" 之后的 "/..."
}

std::string get_default_config_file() {
    return get_default_config_dir() + "/daemon.json";
}

ConfigLoadResult apply_config_file(const std::string& path,
                                   falcon::daemon::rpc::JsonRpcServerConfig& rpc_config,
                                   DaemonConfig& daemon_config,
                                   std::string& task_db_path,
                                   bool& enable_rpc,
                                   bool& run_as_daemon,
                                   DownloadConfig& download_config,
                                   P2spConfig& p2sp_config,
                                   BrowseConfig& browse_config,
                                   AccountGateConfig& account_gate_config,
                                   SearchConfig& search_config) {
    ConfigLoadResult result;

    std::ifstream in(path);
    if (!in) {
        result.error = "cannot open config file: " + path;
        return result;
    }

    nlohmann::json root;
    try {
        in >> root;
    } catch (const std::exception& e) {
        result.error = std::string("failed to parse config file: ") + e.what();
        return result;
    }
    if (!root.is_object()) {
        result.error = "config file root must be a JSON object";
        return result;
    }

    // 允许的节与各节键集合（未知键告警不失败——向前兼容）
    const std::string known_sections[] = {"rpc", "daemon", "storage", "download", "mcp",
                                          "search", "p2sp", "browse", "account"};

    for (auto it = root.begin(); it != root.end(); ++it) {
        bool known = false;
        for (const auto& section : known_sections) {
            if (it.key() == section) {
                known = true;
                break;
            }
        }
        if (!known) {
            result.warnings.push_back("unknown config section: " + it.key());
        }
    }

    if (root.contains("rpc")) {
        const auto& rpc = root.at("rpc");
        if (!rpc.is_object()) {
            result.error = "'rpc' section must be an object";
            return result;
        }
        warn_unknown_keys(rpc, {"enabled", "host", "port", "secret",
                                "allow_origin_all"},
                          "rpc", result.warnings);
        if (!read_key(rpc, "enabled", enable_rpc, result.error)) return result;
        if (!read_key(rpc, "host", rpc_config.bind_address, result.error)) return result;
        if (!read_key(rpc, "port", rpc_config.listen_port, result.error)) return result;
        if (!read_key(rpc, "secret", rpc_config.secret, result.error)) return result;
        if (!read_key(rpc, "allow_origin_all", rpc_config.allow_origin_all, result.error)) {
            return result;
        }
    }

    if (root.contains("daemon")) {
        const auto& daemon = root.at("daemon");
        if (!daemon.is_object()) {
            result.error = "'daemon' section must be an object";
            return result;
        }
        warn_unknown_keys(daemon, {"run_as_daemon", "pid_file", "working_dir",
                                   "log_file"},
                          "daemon", result.warnings);
        if (!read_key(daemon, "run_as_daemon", run_as_daemon, result.error)) return result;
        // pid_file 显式给出即创建（与 --pid-file 行为一致）
        if (!read_path_key(daemon, "pid_file", daemon_config.pid_file, result.error)) {
            return result;
        }
        if (!daemon_config.pid_file.empty()) {
            daemon_config.create_pid_file = true;
        }
        if (!read_path_key(daemon, "working_dir", daemon_config.working_dir, result.error)) {
            return result;
        }
        if (!read_path_key(daemon, "log_file", daemon_config.log_file, result.error)) {
            return result;
        }
    }

    if (root.contains("storage")) {
        const auto& storage = root.at("storage");
        if (!storage.is_object()) {
            result.error = "'storage' section must be an object";
            return result;
        }
        warn_unknown_keys(storage, {"task_db_path"}, "storage", result.warnings);
        if (!read_path_key(storage, "task_db_path", task_db_path, result.error)) {
            return result;
        }
    }

    if (root.contains("download")) {
        const auto& download = root.at("download");
        if (!download.is_object()) {
            result.error = "'download' section must be an object";
            return result;
        }
        warn_unknown_keys(download, {"max_concurrent_tasks",
                                     "max_overall_speed_limit"},
                          "download", result.warnings);
        // optional 语义：键出现才覆盖，未出现保持引擎默认
        if (download.contains("max_concurrent_tasks")) {
            std::size_t value = 0;
            if (!read_key(download, "max_concurrent_tasks", value, result.error)) {
                return result;
            }
            download_config.max_concurrent_tasks = value;
        }
        if (download.contains("max_overall_speed_limit")) {
            std::uint64_t value = 0;
            if (!read_key(download, "max_overall_speed_limit", value, result.error)) {
                return result;
            }
            download_config.max_overall_speed_limit = value;
        }
    }

    if (root.contains("mcp")) {
        const auto& mcp = root.at("mcp");
        if (!mcp.is_object()) {
            result.error = "'mcp' section must be an object";
            return result;
        }
        warn_unknown_keys(mcp, {"enabled"}, "mcp", result.warnings);
        if (!read_key(mcp, "enabled", rpc_config.mcp_enabled, result.error)) return result;
    }

    // 资源搜索（默认关）：enabled=true 才装配 SearchService 注入 RPC；
    // engines_path 缺省 = 配置目录 engines.json（与桌面发现页同一份）
    if (root.contains("search")) {
        const auto& search = root.at("search");
        if (!search.is_object()) {
            result.error = "'search' section must be an object";
            return result;
        }
        warn_unknown_keys(search, {"enabled", "engines_path"}, "search", result.warnings);
        if (!read_key(search, "enabled", search_config.enabled, result.error)) return result;
        if (!read_path_key(search, "engines_path", search_config.engines_path, result.error)) {
            return result;
        }
    }

    // P2SP 共享与 Rendezvous 接入（§16.5）：share.* 可 SIGHUP 热更，
    // rendezvous.* 变化需重启（main 侧对比告警）
    if (root.contains("p2sp")) {
        const auto& p2sp = root.at("p2sp");
        if (!p2sp.is_object()) {
            result.error = "'p2sp' section must be an object";
            return result;
        }
        warn_unknown_keys(p2sp, {"share", "rendezvous"}, "p2sp", result.warnings);

        if (p2sp.contains("share")) {
            const auto& share = p2sp.at("share");
            if (!share.is_object()) {
                result.error = "'p2sp.share' section must be an object";
                return result;
            }
            warn_unknown_keys(share, {"enabled", "mode", "one_way", "ttl_s",
                                      "hash_delay_s", "announce_mirrors"},
                              "p2sp.share", result.warnings);
            if (!read_key(share, "enabled", p2sp_config.share.enabled, result.error)) {
                return result;
            }
            if (share.contains("mode")) {
                std::string value;
                if (!read_key(share, "mode", value, result.error)) return result;
                // 非法值告警保留 standard（拼错模式名不静默失效，
                // 拼错模式名不静默失效，也不至于让守护进程起不来
                if (value != "standard" && value != "hash_only") {
                    result.warnings.push_back(
                        "invalid value for key 'p2sp.share.mode': " + value +
                        " (expected \"standard\" or \"hash_only\"), keeping \"standard\"");
                } else {
                    p2sp_config.share.mode = value;
                }
            }
            if (!read_key(share, "one_way", p2sp_config.share.one_way, result.error)) {
                return result;
            }
            if (!read_key(share, "ttl_s", p2sp_config.share.ttl_s, result.error)) {
                return result;
            }
            if (!read_key(share, "hash_delay_s", p2sp_config.share.hash_delay_s, result.error)) {
                return result;
            }
            if (!read_key(share, "announce_mirrors", p2sp_config.share.announce_mirrors,
                          result.error)) {
                return result;
            }
        }

        if (p2sp.contains("rendezvous")) {
            const auto& rdv = p2sp.at("rendezvous");
            if (!rdv.is_object()) {
                result.error = "'p2sp.rendezvous' section must be an object";
                return result;
            }
            warn_unknown_keys(rdv, {"host", "port", "server_token", "group_token",
                                    "advertise_addr", "advertise_direct"},
                              "p2sp.rendezvous", result.warnings);
            if (!read_key(rdv, "host", p2sp_config.rendezvous.host, result.error)) {
                return result;
            }
            if (!read_key(rdv, "port", p2sp_config.rendezvous.port, result.error)) {
                return result;
            }
            if (!read_key(rdv, "server_token", p2sp_config.rendezvous.server_token,
                          result.error)) {
                return result;
            }
            if (!read_key(rdv, "group_token", p2sp_config.rendezvous.group_token,
                          result.error)) {
                return result;
            }
            if (!read_key(rdv, "advertise_addr", p2sp_config.rendezvous.advertise_addr,
                          result.error)) {
                return result;
            }
            if (!read_key(rdv, "advertise_direct", p2sp_config.rendezvous.advertise_direct,
                          result.error)) {
                return result;
            }
        }
    }

    // Web 端目录浏览（todo NAS-011）：下载根 + 可浏览存储条目。
    // 条目缺 name/type 或 type 非法 → 告警跳过（不炸整份配置）
    if (root.contains("browse")) {
        const auto& browse = root.at("browse");
        if (!browse.is_object()) {
            result.error = "'browse' section must be an object";
            return result;
        }
        warn_unknown_keys(browse, {"downloads_dir", "storages"},
                          "browse", result.warnings);
        if (!read_path_key(browse, "downloads_dir", browse_config.downloads_dir,
                           result.error)) {
            return result;
        }
        if (browse.contains("storages")) {
            const auto& storages = browse.at("storages");
            if (!storages.is_array()) {
                result.error = "'browse.storages' must be an array";
                return result;
            }
            for (std::size_t i = 0; i < storages.size(); ++i) {
                const auto& item = storages.at(i);
                if (!item.is_object()) {
                    result.error = "'browse.storages' entries must be objects";
                    return result;
                }
                warn_unknown_keys(item,
                                  {"name", "type", "endpoint", "username",
                                   "password", "access_key", "secret_key",
                                   "region", "bucket", "timeout_seconds"},
                                  "browse.storages[]", result.warnings);
                BrowseStorageEntry entry;
                if (!read_key(item, "name", entry.name, result.error)) return result;
                if (!read_key(item, "type", entry.type, result.error)) return result;
                if (!read_key(item, "endpoint", entry.endpoint, result.error)) return result;
                if (!read_key(item, "username", entry.username, result.error)) return result;
                if (!read_key(item, "password", entry.password, result.error)) return result;
                if (!read_key(item, "access_key", entry.access_key, result.error)) return result;
                if (!read_key(item, "secret_key", entry.secret_key, result.error)) return result;
                if (!read_key(item, "region", entry.region, result.error)) return result;
                if (!read_key(item, "bucket", entry.bucket, result.error)) return result;
                if (!read_key(item, "timeout_seconds", entry.timeout_seconds,
                              result.error)) {
                    return result;
                }
                if (entry.name.empty() || entry.type.empty()) {
                    result.warnings.push_back(
                        "browse.storages[" + std::to_string(i)
                        + "] missing 'name' or 'type', skipped");
                    continue;
                }
                if (entry.type != "webdav" && entry.type != "s3"
                    && entry.type != "sftp" && entry.type != "smb") {
                    result.warnings.push_back(
                        "browse.storages[" + std::to_string(i)
                        + "] unsupported type '" + entry.type + "' (expected "
                        "\"webdav\", \"s3\", \"sftp\" or \"smb\"), skipped");
                    continue;
                }
                browse_config.storages.push_back(std::move(entry));
            }
        }
    }

    // 强身份门（ACC-SRV-006）：http(s) 地址 + 服务令牌
    if (root.contains("account")) {
        const auto& account = root.at("account");
        if (!account.is_object()) {
            result.error = "'account' section must be an object";
            return result;
        }
        warn_unknown_keys(account,
                          {"url", "service_token", "timeout_ms", "devices_file"},
                          "account", result.warnings);
        if (!read_key(account, "url", account_gate_config.url,
                             result.error) ||
            !read_key(account, "service_token",
                             account_gate_config.service_token,
                             result.error) ||
            !read_path_key(account, "devices_file",
                                  account_gate_config.devices_file,
                                  result.error)) {
            return result;
        }
        if (account.contains("timeout_ms")) {
            if (!account.at("timeout_ms").is_number_integer() ||
                account.at("timeout_ms").get<int>() < 100 ||
                account.at("timeout_ms").get<int>() > 60000) {
                result.error =
                    "'account.timeout_ms' must be an integer in [100, 60000]";
                return result;
            }
            account_gate_config.timeout_ms =
                account.at("timeout_ms").get<int>();
        }
    }

    result.ok = true;
    return result;
}

} // namespace falcon::daemon
