/**
 * @file search_service.cpp
 * @brief 多域资源搜索服务实现（network/local/cloud 统一分发）
 * @author Falcon Team
 * @date 2026-12-27
 */

#include "search_service.hpp"

#include <falcon/drives/resource_search.hpp>
#include <falcon/event_listener.hpp>  // falcon::to_string(TaskStatus)

#include "browse_service.hpp"
#include "storage/task_storage.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <optional>

namespace falcon::daemon::rpc {
namespace {

/// 单个网络域 SearchResult → JSON 对象（字段名与 MCP 工具 schema 一致）
nlohmann::json network_result_to_json(const falcon::search::SearchResult& r) {
    return nlohmann::json{
        {"scope", "network"},
        {"title", r.title},
        {"url", r.url},
        {"source", r.source},
        {"size", r.size},
        {"type", r.type},
        {"seeds", r.seeds},
        {"peers", r.peers},
        {"confidence", r.confidence},
        {"hash", r.hash},
        {"publish_date", r.publish_date},
    };
}

/// 大小写不敏感子串匹配（本地/云盘域的轻量关键词过滤）
bool icontains(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    auto lower = [](unsigned char c) { return std::tolower(c); };
    return std::search(haystack.begin(), haystack.end(),
                       needle.begin(), needle.end(),
                       [&](char a, char b) {
                           return lower(static_cast<unsigned char>(a)) ==
                                  lower(static_cast<unsigned char>(b));
                       }) != haystack.end();
}

/// options 可选整数字段读取（缺失用默认；类型错/越界报 -32602）
bool read_opt_int(const nlohmann::json& opts, const char* key,
                  long long& target, long long min, long long max,
                  std::string& error) {
    if (!opts.contains(key)) return true;
    if (!opts.at(key).is_number_integer()) {
        error = std::string("option '") + key + "' must be an integer";
        return false;
    }
    const long long value = opts.at(key).get<long long>();
    if (value < min || value > max) {
        error = std::string("option '") + key + "' out of range [" +
                std::to_string(min) + ", " + std::to_string(max) + "]";
        return false;
    }
    target = value;
    return true;
}

bool read_opt_string(const nlohmann::json& opts, const char* key,
                     std::string& target, std::string& error) {
    if (!opts.contains(key)) return true;
    if (!opts.at(key).is_string()) {
        error = std::string("option '") + key + "' must be a string";
        return false;
    }
    target = opts.at(key).get<std::string>();
    return true;
}

} // namespace

SearchService::SearchService(std::string engines_path,
                             falcon::daemon::TaskStorage* task_storage,
                             BrowseService* browse_service)
    : engines_path_(std::move(engines_path)),
      task_storage_(task_storage),
      browse_service_(browse_service) {}

SearchService::~SearchService() = default;

nlohmann::json SearchService::search_local(const std::string& keyword,
                                           int limit) {
    nlohmann::json out = nlohmann::json::array();
#ifdef FALCON_HAS_SQLITE3
    if (!task_storage_) return out;  // local 域后端未注入（无 SQLite）

    falcon::daemon::TaskQueryOptions q;
    q.keyword = keyword;
    q.limit = limit;
    q.include_options = false;
    q.require_complete = true;
    for (const auto& rec : task_storage_->list_tasks(q)) {
        const std::string filename =
            std::filesystem::path(rec.output_path).filename().generic_string();
        out.push_back(nlohmann::json{
            {"scope", "local"},
            {"title", filename.empty() ? rec.url : filename},
            {"url", rec.url},
            {"path", rec.output_path},
            {"status", falcon::to_string(rec.status)},
            {"size", rec.total_bytes},
            {"downloaded", rec.downloaded_bytes},
            {"progress", rec.progress},
        });
        if (limit > 0 && static_cast<int>(out.size()) >= limit) break;
    }
#else
    (void)keyword;
    (void)limit;
#endif
    return out;
}

nlohmann::json SearchService::search_cloud(const std::string& keyword,
                                           int limit,
                                           const std::function<bool()>& stopped) {
    nlohmann::json out = nlohmann::json::array();
    if (!browse_service_) return out;  // cloud 域后端未注入
    if (stopped && stopped()) return out;

    const nlohmann::json storages =
        browse_service_->list_storages(nlohmann::json::array());
    if (!storages.is_array()) return out;
    for (const auto& storage : storages) {
        if (stopped && stopped()) break;
        if (!storage.contains("name") || !storage.at("name").is_string()) continue;
        const std::string name = storage.at("name").get<std::string>();
        // 深度受限：只列根目录匹配（云存储无服务端搜索，递归每层一个 list
        // 请求会拖垮搜索）
        auto outcome = browse_service_->list_storage_dir(
            nlohmann::json::array({name, "/"}));
        if (!std::holds_alternative<nlohmann::json>(outcome)) continue;  // 该存储列表失败跳过
        const auto& result = std::get<nlohmann::json>(outcome);
        if (!result.contains("entries") || !result.at("entries").is_array()) continue;
        for (const auto& entry : result.at("entries")) {
            if (stopped && stopped()) return out;
            if (!entry.contains("name") || !entry.at("name").is_string()) continue;
            const std::string entry_name = entry.at("name").get<std::string>();
            if (!icontains(entry_name, keyword)) continue;
            out.push_back(nlohmann::json{
                {"scope", "cloud"},
                {"title", entry_name},
                {"storage", name},
                {"path", "/" + entry_name},
                {"type", entry.value("type", "file")},
                {"size", entry.value("size", 0)},
            });
            if (limit > 0 && static_cast<int>(out.size()) >= limit) return out;
        }
    }
    return out;
}

RpcDispatchOutcome SearchService::search(const nlohmann::json& params,
                                         SearchTelemetry* telemetry) {
    SearchTelemetry local_telemetry;
    if (!telemetry) telemetry = &local_telemetry;
    const auto started = std::chrono::steady_clock::now();
    auto finish_telemetry = [&]() {
        telemetry->elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
    };

    // params = [keyword, options?]（token 已由分发层剥离）
    if (!params.is_array() || params.empty() || params.size() > 2 ||
        !params.at(0).is_string() || params.at(0).get<std::string>().empty()) {
        return RpcDispatchFailure{
            -32602, "falcon.search requires params [keyword, options?]"};
    }
    const std::string keyword = params.at(0).get<std::string>();

    // 查询域：默认 ["network"]；子集校验，未知域报 -32602
    std::vector<std::string> scopes{"network"};
    nlohmann::json opts = nlohmann::json::object();
    long long limit = 50;
    long long timeout_ms = 0;
    if (params.size() == 2) {
        opts = params.at(1);
        if (!opts.is_object()) {
            return RpcDispatchFailure{-32602, "falcon.search options must be an object"};
        }
        std::string error;
        if (!read_opt_int(opts, "limit", limit, 1, 500, error) ||
            !read_opt_int(opts, "timeout_ms", timeout_ms, 1, 60000, error)) {
            return RpcDispatchFailure{-32602, error};
        }
        if (opts.contains("scopes")) {
            const auto& sc = opts.at("scopes");
            if (!sc.is_array()) {
                return RpcDispatchFailure{-32602, "option 'scopes' must be an array"};
            }
            scopes.clear();
            for (const auto& s : sc) {
                if (!s.is_string() || (s.get<std::string>() != "network" &&
                                       s.get<std::string>() != "local" &&
                                       s.get<std::string>() != "cloud")) {
                    return RpcDispatchFailure{
                        -32602,
                        "option 'scopes' must be a subset of "
                        "[\"network\",\"local\",\"cloud\"]"};
                }
                scopes.push_back(s.get<std::string>());
            }
            if (scopes.empty()) {
                return RpcDispatchFailure{-32602, "option 'scopes' must not be empty"};
            }
        }
    }

    // 多范围共享墙钟上限与取消标志：任一范围超时/取消即停止后续范围，
    // 已产出的结果仍按成功返回（并在 telemetry 中记录部分失败）。
    const std::optional<std::chrono::steady_clock::time_point> deadline =
        timeout_ms > 0
            ? std::make_optional(started + std::chrono::milliseconds(timeout_ms))
            : std::nullopt;
    auto remaining_ms = [&]() -> long long {
        if (!deadline) return -1;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            *deadline - std::chrono::steady_clock::now()).count();
        return left > 0 ? left : 0;
    };
    const auto cancel = std::atomic_load(&cancel_flag_);
    auto stopped = [&]() {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            telemetry->cancelled = true;
            return true;
        }
        if (deadline && remaining_ms() == 0) {
            telemetry->timed_out = true;
            return true;
        }
        return false;
    };

    nlohmann::json out = nlohmann::json::array();
    const int per_scope = static_cast<int>(limit);
    for (const auto& scope : scopes) {
        if (stopped()) break;
        if (scope == "local") {
            for (const auto& item : search_local(keyword, per_scope)) out.push_back(item);
        } else if (scope == "cloud") {
            for (const auto& item : search_cloud(keyword, per_scope, stopped)) {
                out.push_back(item);
            }
        } else {  // network
            falcon::search::SearchQuery query;
            query.keyword = keyword;
            query.limit = static_cast<size_t>(per_scope);
            // 透传可选网络域过滤项
            std::string error;
            long long min_seeds = query.min_seeds;
            long long page = query.page;
            if (!read_opt_int(opts, "min_seeds", min_seeds, 0, 1000000, error) ||
                !read_opt_int(opts, "page", page, 1, 100000, error) ||
                !read_opt_string(opts, "category", query.category, error) ||
                !read_opt_string(opts, "sort_by", query.sort_by, error)) {
                return RpcDispatchFailure{-32602, error};
            }
            if (opts.contains("sort_desc")) {
                if (!opts.at("sort_desc").is_boolean()) {
                    return RpcDispatchFailure{-32602, "option 'sort_desc' must be a boolean"};
                }
                query.sort_desc = opts.at("sort_desc").get<bool>();
            }
            query.min_seeds = static_cast<int>(min_seeds);
            query.page = static_cast<int>(page);
            query.cancel = cancel;
            std::vector<std::string> provider_errors;
            query.failed_providers = &provider_errors;

            std::vector<falcon::search::SearchResult> results;
            {
                // 加载配置与搜索全程串行：resource_search 插件句柄复用、
                // 并发安全不由门面保证（与 BrowseService 浏览器实例同款纪律）
                std::unique_lock<std::timed_mutex> lock(mutex_, std::defer_lock);
                if (!cancel && !deadline) lock.lock();
                while (!lock.owns_lock() && !stopped()) {
                    lock.try_lock_for(std::chrono::milliseconds(
                        deadline ? std::min<long long>(remaining_ms(), 20) : 20));
                }
                if (stopped()) break;
                falcon::search::ResourceSearchManager manager;
                if (!manager.load_config(engines_path_)) {
                    const std::string msg =
                        "Search unavailable: failed to load engines config '" +
                        engines_path_ +
                        "' (resource_search plugin missing or config invalid)";
                    telemetry->scope_errors.push_back("network: " + msg);
                    continue;  // 部分失败：其他范围的结果仍应返回
                }
                if (stopped()) break;
                if (deadline) {
                    const auto left = remaining_ms();
                    if (left <= 0) {
                        telemetry->timed_out = true;
                        break;
                    }
                    query.overall_timeout_ms = static_cast<int>(left);
                    query.timeout_seconds = static_cast<int>((left + 999) / 1000);
                }
                results = manager.search_all(query);
            }
            telemetry->network_scanned += results.size();
            for (const auto& err : provider_errors) {
                telemetry->scope_errors.push_back("network: " + err);
            }
            for (const auto& r : results) out.push_back(network_result_to_json(r));
        }
    }
    stopped();
    telemetry->serialized = out.size();
    finish_telemetry();
    if (out.empty() && !telemetry->scope_errors.empty()) {
        std::string joined;
        for (const auto& err : telemetry->scope_errors) {
            if (!joined.empty()) joined += "; ";
            joined += err;
        }
        return RpcDispatchFailure{-32603, joined};
    }
    return out;
}

} // namespace falcon::daemon::rpc
