/**
 * @file search_service.cpp
 * @brief 资源搜索服务实现（drives ResourceSearchManager 薄封装）
 * @author Falcon Team
 * @date 2026-12-27
 */

#include "search_service.hpp"

#include <falcon/drives/resource_search.hpp>

namespace falcon::daemon::rpc {
namespace {

/// 单个 SearchResult → JSON 对象（字段名与 MCP 工具 schema 一致）
nlohmann::json result_to_json(const falcon::search::SearchResult& r) {
    return nlohmann::json{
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

SearchService::SearchService(std::string engines_path)
    : engines_path_(std::move(engines_path)) {}

SearchService::~SearchService() = default;

RpcDispatchOutcome SearchService::search(const nlohmann::json& params) {
    // params = [keyword, options?]（token 已由分发层剥离）
    if (!params.is_array() || params.empty() || params.size() > 2 ||
        !params.at(0).is_string() || params.at(0).get<std::string>().empty()) {
        return RpcDispatchFailure{
            -32602, "falcon.search requires params [keyword, options?]"};
    }

    falcon::search::SearchQuery query;
    query.keyword = params.at(0).get<std::string>();

    if (params.size() == 2) {
        const auto& opts = params.at(1);
        if (!opts.is_object()) {
            return RpcDispatchFailure{-32602, "falcon.search options must be an object"};
        }
        std::string error;
        long long limit = static_cast<long long>(query.limit);
        long long min_seeds = query.min_seeds;
        long long page = query.page;
        if (!read_opt_int(opts, "limit", limit, 1, 500, error) ||
            !read_opt_int(opts, "min_seeds", min_seeds, 0, 1000000, error) ||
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
        // 未显式 sort_by 时 sort_desc 无意义（沿用门面默认降序），保持现状
        query.limit = static_cast<size_t>(limit);
        query.min_seeds = static_cast<int>(min_seeds);
        query.page = static_cast<int>(page);
    }

    std::vector<falcon::search::SearchResult> results;
    {
        // 加载配置与搜索全程串行：resource_search 插件句柄复用、并发安全
        // 不由门面保证（与 BrowseService 浏览器实例同款纪律）
        std::lock_guard<std::mutex> lock(mutex_);
        falcon::search::ResourceSearchManager manager;
        if (!manager.load_config(engines_path_)) {
            return RpcDispatchFailure{
                -32603,
                "Search unavailable: failed to load engines config '" +
                    engines_path_ +
                    "' (resource_search plugin missing or config invalid)"};
        }
        results = manager.search_all(query);
    }

    nlohmann::json out = nlohmann::json::array();
    for (const auto& r : results) out.push_back(result_to_json(r));
    return out;
}

} // namespace falcon::daemon::rpc
