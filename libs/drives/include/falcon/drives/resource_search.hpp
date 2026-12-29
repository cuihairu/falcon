/**
 * @file resource_search.hpp
 * @brief 资源搜索插件接口定义
 * @author Falcon Team
 * @date 2025-12-21
 */

#pragma once

#include <falcon/protocol_handler.hpp>
#include <atomic>
#include <string>
#include <vector>
#include <memory>
#include <functional>
#include <map>

namespace falcon {
namespace search {

/**
 * @brief 搜索结果项
 */
struct SearchResult {
    std::string title;           // 资源标题
    std::string url;             // 下载链接（magnet/http/torrent）
    std::string source;          // 来源网站
    size_t size = 0;             // 文件大小（字节）
    std::string type;            // 资源类型（video/audio/software等）
    int seeds = 0;               // 种子数（BT资源）
    int peers = 0;               // 连接数（BT资源）
    double confidence = 0.0;     // 置信度（0.0-1.0）
    std::string hash;            // 资源哈希值
    std::string publish_date;    // 发布日期
    std::map<std::string, std::string> metadata;  // 额外元数据
};

/**
 * @brief 搜索查询参数
 */
struct SearchQuery {
    std::string keyword;         // 搜索关键词
    std::string category;        // 分类筛选（可选）
    size_t min_size = 0;         // 最小文件大小（可选）
    size_t max_size = 0;         // 最大文件大小（可选）
    int min_seeds = 0;           // 最小种子数（可选）
    size_t limit = 50;           // 结果数量限制
    int page = 1;                // 页码
    std::string sort_by;         // 排序字段（size/seeds/date）
    bool sort_desc = true;       // 是否降序
    int timeout_seconds = 30;    // 单站请求超时（<=0 由 manager 用全局值补）
    int overall_timeout_ms = 0;  // 整次搜索墙钟上限（<=0 不限）
    std::shared_ptr<std::atomic<bool>> cancel;  // 可选共享取消标志（在途任务安全持有）
    std::vector<std::string>* failed_providers = nullptr; // 可选部分失败收集
};

/**
 * @brief 搜索引擎配置
 */
struct SearchEngineConfig {
    std::string name;            // 搜索引擎名称
    std::string base_url;        // 基础URL
    std::string search_path;     // 搜索路径
    std::map<std::string, std::string> headers;     // HTTP头
    std::map<std::string, std::string> params;      // 默认参数
    std::string encoding = "utf-8";  // 响应编码
    int delay_ms = 1000;         // 请求延迟（毫秒）
    bool enabled = true;         // 是否启用
    double weight = 1.0;         // 权重（用于结果排序）

    // 新增：响应格式支持
    std::string response_format = "html";  // html, json, xml
    std::map<std::string, std::string> selectors;  // CSS选择器（用于HTML解析）
    std::string path_pattern;    // 路径模式（如：/{query_letter}/{page}）
};

/**
 * @brief 资源搜索器接口
 */
class ISearchProvider {
public:
    virtual ~ISearchProvider() = default;

    /**
     * @brief 获取搜索引擎名称
     */
    virtual std::string name() const = 0;

    /**
     * @brief 搜索资源
     * @param query 搜索查询参数
     * @return 搜索结果列表
     */
    virtual std::vector<SearchResult> search(const SearchQuery& query) = 0;

    /**
     * @brief 引擎排序权重（todo UI-FIND-001）
     *
     * 多引擎合并的默认排序（置信度）按「置信度 × 权重」打分：权重越大
     * 该引擎结果越靠前；显式 sort_by（size/seeds/date）不受权重干扰。
     * 缺省 1.0 = 权重不参与（与历史行为一致）；负值/NaN 按 0 处理。
     */
    virtual double weight() const { return 1.0; }


    /**
     * @brief 检查搜索引擎是否可用
     */
    virtual bool is_available() = 0;

    /**
     * @brief 获取搜索延迟（毫秒）
     */
    virtual int get_delay() const { return 1000; }
};

/**
 * @brief 资源搜索管理器
 */
class ResourceSearchManager {
public:
    ResourceSearchManager();
    ~ResourceSearchManager();

    /**
     * @brief 注册搜索引擎
     */
    void register_provider(std::unique_ptr<ISearchProvider> provider);

    /**
     * @brief 从配置文件加载搜索引擎
     */
    bool load_config(const std::string& config_file);

    /**
     * @brief 搜索所有启用的搜索引擎
     */
    std::vector<SearchResult> search_all(const SearchQuery& query);

    /**
     * @brief 搜索指定的搜索引擎
     */
    std::vector<SearchResult> search_providers(
        const SearchQuery& query,
        const std::vector<std::string>& provider_names
    );

    /**
     * @brief 获取已注册的搜索引擎列表
     */
    std::vector<std::string> get_providers() const;

    /**
     * @brief 获取搜索建议（自动补全）
     */
    std::vector<std::string> get_suggestions(const std::string& keyword);

    /**
     * @brief 设置全局搜索延迟
     */
    void set_global_delay(int delay_ms);

    /**
     * @brief 同时向几个站点发起搜索（默认 3；<=0 按 1）
     *
     * search_all() 以信号量限制在途 provider 数，超出的引擎排队等空位。
     */
    void set_search_concurrency(int concurrency);

    /**
     * @brief 单站请求超时（秒，默认 30；<=0 按 30）
     *
     * 传给插件侧 HTTP 请求（curl CURLOPT_TIMEOUT）。
     */
    void set_request_timeout_seconds(int seconds);

    /**
     * @brief 启用/禁用搜索引擎
     */
    void enable_provider(const std::string& name, bool enabled);

private:
    class Impl;
    std::unique_ptr<Impl> p_impl;
};

/**
 * @brief 通用网页爬虫基类
 */
class WebCrawlerBase {
public:
    WebCrawlerBase(const SearchEngineConfig& config);
    virtual ~WebCrawlerBase() = default;

protected:
    /**
     * @brief 发送HTTP GET请求
     */
    std::string http_get(const std::string& url, const std::map<std::string, std::string>& params = {});

    /**
     * @brief 解析HTML内容（简单实现）
     */
    std::vector<std::map<std::string, std::string>> parse_html(
        const std::string& html,
        const std::string& item_selector,
        const std::map<std::string, std::string>& field_selectors
    );

    /**
     * @brief URL编码
     */
    std::string url_encode(const std::string& str);

    /**
     * @brief 解析文件大小
     */
    size_t parse_size(const std::string& size_str);

    /**
     * @brief 解析日期
     */
    std::string parse_date(const std::string& date_str);

    SearchEngineConfig config_;
    int last_request_time_ = 0;
};

/**
 * @brief 内部解析工具（可单元测试）
 *
 * 这些函数被 GenericSearchProvider 内部调用，但通过 detail 命名空间
 * 暴露以便离线单元测试（无需网络/curl）。
 */
namespace detail {

/// 基于 selectors 的通用 HTML 解析
/// selectors 为正则模式映射，必需键：item（用于切分结果项）
/// 可选键：title/url/magnet/size/seeds/peers/hash/date/type
/// 每个字段正则的第一个捕获组将被填入对应 SearchResult 字段
std::vector<SearchResult> parse_html_by_selectors(const std::string& html,
                                                  const SearchEngineConfig& config);

/// 将单个 selector 捕获值映射到 SearchResult 对应字段
void apply_selector_field(SearchResult& result,
                          const std::string& key,
                          const std::string& value);

/// 基于种子数和文件大小计算置信度（0.0-1.0）
double calculate_confidence(const SearchResult& result);

/// 人类可读大小文本解析（"1.5GB" 等单位后缀，无法解析返回 0）
size_t parse_size(const std::string& size_str);

/// magnet: 链接解析（btih 40 位十六进制哈希 + dn 显示名经 url_decode）
SearchResult parse_magnet_link(const std::string& magnet_url);

/// 百分号解码（'+' 转空格；非法或截断的转义原样保留）
std::string url_decode(const std::string& str);

} // namespace detail

} // namespace search
} // namespace falcon
