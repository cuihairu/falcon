#pragma once

/**
 * @file search_service.hpp
 * @brief 资源搜索服务（falcon.search 扩展方法）
 *
 * 背靠 drives ResourceSearchManager（dlopen 的 resource_search 插件 +
 * engines.json 引擎配置，与桌面发现页同一数据面），向 JSON-RPC 与 MCP
 * （falcon_search 工具薄翻译）暴露结构化候选：标题 / 下载链接 / 大小 /
 * 种子数 / 类型 / 来源 / 置信度。AI host 拿到候选后自行挑选并走
 * falcon_add_download 完成下载闭环。
 *
 * 外呼第三方搜索站的行为仅在 daemon.json "search"."enabled"=true 时装配
 * （默认关，不产生任何外网请求）；未注入时报 -32603，与 browse 等同语义。
 * 所有入口线程安全（RPC 工作线程并发调用）：加载配置与搜索全程一把互斥
 * 串行——resource_search 插件句柄复用、并发安全不由门面保证（与
 * BrowseService 浏览器实例同款纪律）。
 *
 * @author Falcon Team
 * @date 2026-12-27
 */

#include <nlohmann/json.hpp>

#include "rpc_dispatch_result.hpp"

#include <mutex>
#include <string>

namespace falcon::daemon::rpc {

class SearchService {
public:
    /// @param engines_path engines.json 路径（~ 已展开；与桌面发现页同一份）
    explicit SearchService(std::string engines_path);
    ~SearchService();

    SearchService(const SearchService&) = delete;
    SearchService& operator=(const SearchService&) = delete;

    /// falcon.search params = [keyword, options?]
    /// options 可选键：category(string) / limit(int>0) / min_seeds(int>=0) /
    /// page(int>0) / sort_by("size"|"seeds"|"date") / sort_desc(bool)。
    /// 返回结果对象数组：{title,url,source,size,type,seeds,peers,confidence,
    /// hash,publish_date}。参数形状错误 / 引擎配置缺失或非法 / 插件未加载 →
    /// RpcDispatchFailure。
    RpcDispatchOutcome search(const nlohmann::json& params);

private:
    std::string engines_path_;
    std::mutex mutex_;  ///< 串行化「load_config + search_all」（插件句柄复用）
};

} // namespace falcon::daemon::rpc
