#pragma once

/**
 * @file search_service.hpp
 * @brief 多域资源搜索服务（falcon.search 扩展方法）
 *
 * 统一搜索面，按可选 scope 分发到三类后端，每个结果带 scope 字段标明
 * 来源，AI host 拿到候选后走 falcon_add_download（网络/云盘 URL）或
 * 直接定位本地成品：
 * - **network**：drives ResourceSearchManager（dlopen 的 resource_search
 *   插件 + engines.json 引擎配置，与桌面发现页同一数据面）——外网资源站。
 *   唯一产生外网请求的域。
 * - **local**：TaskStorage（SQLite 任务历史）按关键词匹配 URL 与输出
 *   文件名——「找已下载的东西」，零外网请求。
 * - **cloud**：BrowseService 已配置存储（daemon.json browse.storages 的
 *   webdav/s3/sftp/smb）根目录（深度受限）按文件名匹配——云存储无服务端
 *   搜索，只能列目录匹配。
 *
 * 开关模型：daemon.json "search"."enabled"（默认 false）是总闸——关闭时
 * falcon.search 报 -32603，全程零外网请求；开启时经 options.scopes
 * （默认 ["network"]）选择本次查询的域。本地/云盘域后端（TaskStorage /
 * BrowseService）由 main 一并注入，缺失时该域返回空集（不炸整单）。
 * 所有入口线程安全：network 域 load_config + search_all 一把互斥串行
 * （resource_search 插件句柄复用、并发安全不由门面保证，与 BrowseService
 * 浏览器实例同款纪律）。
 *
 * @author Falcon Team
 * @date 2026-12-27
 */

#include <nlohmann/json.hpp>

#include "rpc_dispatch_result.hpp"

#include <atomic>
#include <cstddef>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace falcon::daemon {
class TaskStorage;
}

namespace falcon::daemon::rpc {

class BrowseService;

/// 多范围搜索诊断：保留部分失败与下推实测所需的统计，不改变 RPC 返回数组形状
struct SearchTelemetry {
    std::vector<std::string> scope_errors;  ///< 部分失败明细（按 scope 前缀）
    std::size_t network_scanned = 0;        ///< 网络域候选结果扫描数
    std::size_t serialized = 0;             ///< 最终序列化条数
    long long elapsed_ms = 0;               ///< 本次搜索墙钟耗时
    bool timed_out = false;
    bool cancelled = false;
};

class SearchService {
public:
    /// @param engines_path engines.json 路径（~ 已展开；与桌面发现页同一份）
    /// @param task_storage 本地域后端（任务历史；空 = local 域不可用）
    /// @param browse_service 云盘域后端（已配置存储；空 = cloud 域不可用）
    SearchService(std::string engines_path,
                  falcon::daemon::TaskStorage* task_storage = nullptr,
                  BrowseService* browse_service = nullptr);
    ~SearchService();

    SearchService(const SearchService&) = delete;
    SearchService& operator=(const SearchService&) = delete;

    /// falcon.search params = [keyword, options?]
    /// options 可选键：scopes(string 数组，"network"|"local"|"cloud" 子集，
    /// 默认 ["network"]) / category / limit(int>0) / min_seeds(int>=0) /
    /// page(int>0) / sort_by("size"|"seeds"|"date") / sort_desc(bool) /
    /// timeout_ms(int 1..60000，整次多范围搜索墙钟上限)。
    /// 返回结果对象数组，各对象含 scope 字段（"network"|"local"|"cloud"）
    /// 与域对应字段。参数形状错误 / 全部范围均失败 → RpcDispatchFailure；
    /// 部分范围失败时返回其余范围结果，并在 telemetry 中记录错误。
    RpcDispatchOutcome search(const nlohmann::json& params,
                              SearchTelemetry* telemetry = nullptr);

    /// 外部共享取消标志（在途搜索任务安全持有引用）
    void set_cancel_flag(std::shared_ptr<std::atomic<bool>> flag) {
        std::atomic_store(&cancel_flag_, std::move(flag));
    }

private:
    nlohmann::json search_local(const std::string& keyword, int limit);
    nlohmann::json search_cloud(const std::string& keyword, int limit,
                                const std::function<bool()>& stopped = {});

    std::string engines_path_;
    falcon::daemon::TaskStorage* task_storage_ = nullptr;  // local scope
    BrowseService* browse_service_ = nullptr;              // cloud scope
    std::timed_mutex mutex_;  ///< 串行化 network 域「load_config + search_all」
    std::shared_ptr<std::atomic<bool>> cancel_flag_;
};

} // namespace falcon::daemon::rpc
