/**
 * @file search_engine_catalog.cpp
 * @brief SearchEngineCatalog 实现（nlohmann JSON + 原子落盘）
 * @author Falcon Team
 * @date 2026-09-28
 */

#include "search_engine_catalog.hpp"

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace falcon::desktop {

namespace {

namespace fs = std::filesystem;

constexpr int kCatalogVersion = 1;

/// 原子写：tmp + rename（失败清 tmp），沿 trash_store save_locked 模板
bool atomic_write(const fs::path& path, const std::string& content)
{
    std::error_code ec;
    if (path.has_parent_path()) {
        fs::create_directories(path.parent_path(), ec);
        ec.clear();
    }
    const fs::path tmp = path.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) {
            return false;
        }
        out << content;
        if (!out.good()) {
            out.close();
            fs::remove(tmp, ec);
            return false;
        }
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

/// 全 disabled 示例模板（engines.json 的首次生成物）
std::string default_template_json()
{
    nlohmann::json engine;
    engine["name"] = "example";
    engine["base_url"] = "https://example.com";
    engine["search_path"] = "/search";
    engine["params"] = nlohmann::json{{"q", ""}};
    engine["response_format"] = "html";
    engine["enabled"] = false; // 模板必须显式 false——manager 侧 enabled 缺省为 true
    engine["delay_ms"] = 2000;
    engine["weight"] = 1.0; // 排序权重：多引擎合并默认排序按 置信度×权重 打分
    engine["selectors"] = nlohmann::json{
        // 自定义定界符 rx——正则内容含 `)"`（href 捕获组），默认 )"( 会被提前终止
        {"item", R"rx(<a class="result-title" href="([^"]+)")rx"},
        {"title", R"(>\s*([^<]{1,200}?)\s*<)"}};

    nlohmann::json root;
    root["version"] = kCatalogVersion;
    // 文档键：drives load_config 静默忽略未知键，借位写给手工编辑者
    root["_usage"] = nlohmann::json{
        {"how_to", "推荐在 Falcon 设置页「资源搜索」组点「添加引擎」按表单填写（校验 + 即时生效）；手工编辑可复制 example 条目按目标站点修改"},
        {"fields", nlohmann::json{
            {"name", "引擎唯一名（设置页显示）"},
            {"base_url", "站点根地址"},
            {"search_path", "搜索路径，与 base_url 拼接；关键词经 params 中留空的 q/search/keyword 键传入"},
            {"params", "查询参数；值留空的 q/search/keyword 键自动填入关键词"},
            {"selectors", "结果解析正则：item 匹配每条结果的起始（捕获组1=链接），title 捕获标题"},
            {"enabled", "是否启用（设置页可切换）"},
            {"delay_ms", "与上一引擎请求的最小间隔毫秒数"},
            {"weight", "排序权重（默认 1.0；发现页合并结果按 置信度×权重 排序，越大越靠前，0 = 不加权）"},
            {"headers", "可选：额外请求头（键值对）"},
            {"global_settings.parallel_requests", "同时向几个站点发起搜索（1-16，默认 3）"},
            {"global_settings.timeout_seconds", "单站请求超时秒数（1-300，默认 30）"},
            {"global_settings.proxy", "出站代理：{enabled, host, port}；enabled=false 时直连"}}}};

    root["global_settings"] = nlohmann::json{
        {"default_delay_ms", 2000},
        {"parallel_requests", 3},
        {"timeout_seconds", 30},
        {"proxy", nlohmann::json{{"enabled", false}, {"host", ""}, {"port", 0}}}};

    root["search_engines"] = nlohmann::json::array({engine});
    return root.dump(2);
}

/// 从 JSON 引擎条目投影 CatalogEngine（name/base_url 非字符串返回 false——
/// 与 drives load_config 直接 .get 抛异常的拒绝语义对齐）
bool engine_from_json(const nlohmann::json& j, CatalogEngine& out)
{
    if (!j.is_object()) {
        return false;
    }
    const auto name = j.find("name");
    const auto base_url = j.find("base_url");
    if (name == j.end() || !name->is_string()
        || base_url == j.end() || !base_url->is_string()) {
        return false;
    }
    out.name = name->get<std::string>();
    out.base_url = base_url->get<std::string>();
    out.search_path = j.value("search_path", std::string{});
    out.response_format = j.value("response_format", std::string{});
    out.enabled = j.value("enabled", true); // 与 manager 侧同缺省
    out.delay_ms = j.value("delay_ms", 2000);
    // 权重宽松投影：非数值（手改出错）按缺省 1.0，不在展示层整份拒绝
    if (const auto it = j.find("weight"); it != j.end() && it->is_number()) {
        out.weight = it->get<double>();
    }

    const auto read_string_map = [&j](const char* key,
                                      std::map<std::string, std::string>& out_map) {
        const auto it = j.find(key);
        if (it == j.end() || !it->is_object()) {
            return;
        }
        for (auto const& [k, v] : it->items()) {
            if (v.is_string()) {
                out_map[k] = v.get<std::string>();
            }
        }
    };
    read_string_map("params", out.params);
    read_string_map("selectors", out.selectors);
    read_string_map("headers", out.headers);
    return true;
}

int clamp_int(int value, int lo, int hi)
{
    return value < lo ? lo : (value > hi ? hi : value);
}

/// global_settings 宽松投影：缺键/类型错按缺省，数值越界收敛到合法区间
/// （与引擎 weight 的宽松语义一致，手改配置不整份拒绝）。
/// 键名以本仓库 config/search_engines.json 既有拼写为准
/// （parallel_requests / timeout_seconds / proxy.enabled），兼容早期别名。
void parse_global_settings(const nlohmann::json& root,
                           CatalogGlobalSettings& out)
{
    out = CatalogGlobalSettings{};
    const auto it = root.find("global_settings");
    if (it == root.end() || !it->is_object()) {
        return;
    }
    const auto& gs = *it;
    const auto int_field = [&gs](const char* key, int fallback) {
        const auto f = gs.find(key);
        return (f != gs.end() && f->is_number_integer())
                   ? f->get<int>() : fallback;
    };
    int parallel = int_field("parallel_requests", 3);
    if (gs.find("parallel_requests") == gs.end()) {
        parallel = int_field("search_concurrency", parallel);
    }
    int timeout = int_field("timeout_seconds", 30);
    if (gs.find("timeout_seconds") == gs.end()) {
        timeout = int_field("search_timeout_seconds", timeout);
    }
    out.parallel_requests = clamp_int(parallel, 1, 16);
    out.timeout_seconds = clamp_int(timeout, 1, 300);

    const auto p = gs.find("proxy");
    if (p == gs.end() || !p->is_object()) {
        return;
    }
    // 历史模板写 enable，随包示例写 enabled——两者都认
    const auto enabled = p->find("enabled");
    const auto enable = p->find("enable");
    if (enabled != p->end() && enabled->is_boolean()) {
        out.proxy_enabled = enabled->get<bool>();
    } else if (enable != p->end() && enable->is_boolean()) {
        out.proxy_enabled = enable->get<bool>();
    }
    const auto host = p->find("host");
    if (host != p->end() && host->is_string()) {
        out.proxy_host = host->get<std::string>();
    }
    const auto port = p->find("port");
    if (port != p->end() && port->is_number_integer()) {
        out.proxy_port = clamp_int(port->get<int>(), 0, 65535);
    }
}

/// 读入完整 JSON 根对象（文件缺失 / 非 object / 解析失败返回 false——
/// 与 load() 的损坏不写盘语义一致，写路径绝不在损坏文件上读改写）
bool load_root(const std::string& path, nlohmann::json& out)
{
    std::ifstream in(path);
    if (!in) {
        return false;
    }
    try {
        out = nlohmann::json::parse(in);
    } catch (const std::exception&) {
        return false;
    }
    return out.is_object();
}

nlohmann::json* find_search_engines(nlohmann::json& root)
{
    const auto arr = root.find("search_engines");
    if (arr == root.end() || !arr->is_array()) {
        return nullptr;
    }
    return &*arr;
}

nlohmann::json* find_engine_by_name(nlohmann::json& arr, const std::string& name)
{
    for (auto& item : arr) {
        if (!item.is_object()) {
            continue;
        }
        const auto it = item.find("name");
        if (it != item.end() && it->is_string()
            && it->get<std::string>() == name) {
            return &item;
        }
    }
    return nullptr;
}

/// 表单可见键写回引擎对象；params/selectors/headers 空表 = 移除键
void apply_engine_fields(nlohmann::json& item, const CatalogEngine& engine)
{
    item["base_url"] = engine.base_url;
    item["search_path"] = engine.search_path;
    item["response_format"] = engine.response_format;
    item["enabled"] = engine.enabled;
    item["delay_ms"] = engine.delay_ms;
    item["weight"] = engine.weight; // 表单可见键（编辑对话框权重框）

    const auto write_string_map = [&item](
        const char* key, const std::map<std::string, std::string>& map) {
        item.erase(key);
        if (!map.empty()) {
            nlohmann::json obj = nlohmann::json::object();
            for (const auto& [k, v] : map) {
                obj[k] = v;
            }
            item[key] = std::move(obj);
        }
    };
    write_string_map("params", engine.params);
    write_string_map("selectors", engine.selectors);
    write_string_map("headers", engine.headers);
}

} // namespace

SearchEngineCatalog::SearchEngineCatalog(std::string path)
    : path_(std::move(path))
{
    if (path_.empty()) {
        path_ = default_path();
    }
}

std::string SearchEngineCatalog::default_path()
{
    // XDG_CONFIG_HOME / HOME / USERPROFILE 依次兜底；全空回落 cwd
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        return (fs::path(xdg) / "falcon" / "engines.json").string();
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return (fs::path(home) / ".config" / "falcon" / "engines.json").string();
    }
    if (const char* profile = std::getenv("USERPROFILE"); profile && *profile) {
        return (fs::path(profile) / ".config" / "falcon" / "engines.json").string();
    }
    return "engines.json";
}

bool SearchEngineCatalog::ensure_default(const std::string& path)
{
    std::error_code ec;
    if (fs::exists(path, ec) && !ec) {
        return true; // 已有配置（含用户手改），绝不覆盖
    }
    return atomic_write(path, default_template_json());
}

bool SearchEngineCatalog::load()
{
    engines_.clear();
    global_settings_ = CatalogGlobalSettings{};
    std::ifstream in(path_);
    if (!in) {
        return false; // 首次使用 / 文件缺失：空目录录，不写盘
    }
    try {
        nlohmann::json root = nlohmann::json::parse(in);
        if (!root.is_object()) {
            return false;
        }
        const auto arr = root.find("search_engines");
        if (arr == root.end() || !arr->is_array()) {
            return false;
        }
        std::vector<CatalogEngine> parsed;
        parsed.reserve(arr->size());
        for (const auto& item : *arr) {
            CatalogEngine engine;
            if (!engine_from_json(item, engine)) {
                return false; // 任一引擎缺 name/base_url：manager 会整份拒绝，
                              // 目录同步按损坏处理保持两侧一致
            }
            parsed.push_back(std::move(engine));
        }
        engines_ = std::move(parsed);
        parse_global_settings(root, global_settings_);
        return true;
    } catch (const std::exception&) {
        engines_.clear();
        global_settings_ = CatalogGlobalSettings{};
        return false; // JSON 损坏按空目录处理，不写盘
    }
}

bool SearchEngineCatalog::set_global_settings(
    const CatalogGlobalSettings& settings)
{
    nlohmann::json root;
    if (!load_root(path_, root)) {
        return false;
    }
    // 保留对象内未知键（default_delay_ms / cache_duration_minutes 等）
    nlohmann::json gs = nlohmann::json::object();
    const auto existing = root.find("global_settings");
    if (existing != root.end() && existing->is_object()) {
        gs = *existing;
    }
    gs["parallel_requests"] = clamp_int(settings.parallel_requests, 1, 16);
    gs["timeout_seconds"] = clamp_int(settings.timeout_seconds, 1, 300);

    nlohmann::json proxy = nlohmann::json::object();
    const auto existing_proxy = gs.find("proxy");
    if (existing_proxy != gs.end() && existing_proxy->is_object()) {
        proxy = *existing_proxy;
    }
    proxy.erase("enable"); // 归一为随包示例的 enabled 拼写
    proxy["enabled"] = settings.proxy_enabled;
    proxy["host"] = settings.proxy_host;
    proxy["port"] = clamp_int(settings.proxy_port, 0, 65535);
    gs["proxy"] = std::move(proxy);

    root["global_settings"] = std::move(gs);
    return atomic_write(path_, root.dump(2));
}

bool SearchEngineCatalog::has_enabled() const
{
    for (const auto& engine : engines_) {
        if (engine.enabled) {
            return true;
        }
    }
    return false;
}

bool SearchEngineCatalog::set_enabled(const std::string& name, bool enabled)
{
    nlohmann::json root;
    if (!load_root(path_, root)) {
        return false;
    }
    const auto arr = root.find("search_engines");
    if (arr == root.end() || !arr->is_array()) {
        return false;
    }
    bool found = false;
    for (auto& item : *arr) {
        if (!item.is_object()) {
            continue;
        }
        const auto it = item.find("name");
        if (it != item.end() && it->is_string() && it->get<std::string>() == name) {
            item["enabled"] = enabled; // 仅改该键，headers/params/selectors 全保留
            found = true;
            break;
        }
    }
    if (!found) {
        return false;
    }
    return atomic_write(path_, root.dump(2));
}

bool SearchEngineCatalog::upsert_engine(const CatalogEngine& engine)
{
    nlohmann::json root;
    if (!load_root(path_, root)) {
        return false;
    }
    auto* arr = find_search_engines(root);
    if (!arr) {
        return false;
    }
    if (auto* existing = find_engine_by_name(*arr, engine.name)) {
        // 仅覆盖表单可见键——该引擎对象上的未知键原样保留
        apply_engine_fields(*existing, engine);
    } else {
        nlohmann::json item = nlohmann::json::object();
        item["name"] = engine.name;
        apply_engine_fields(item, engine);
        arr->push_back(std::move(item));
    }
    return atomic_write(path_, root.dump(2));
}

bool SearchEngineCatalog::remove_engine(const std::string& name)
{
    nlohmann::json root;
    if (!load_root(path_, root)) {
        return false;
    }
    auto* arr = find_search_engines(root);
    if (!arr) {
        return false;
    }
    bool found = false;
    nlohmann::json kept = nlohmann::json::array();
    for (auto& item : *arr) {
        if (!found && item.is_object()) {
            const auto it = item.find("name");
            if (it != item.end() && it->is_string()
                && it->get<std::string>() == name) {
                found = true;
                continue; // 只删第一个同名条目（name 是唯一键）
            }
        }
        kept.push_back(std::move(item));
    }
    if (!found) {
        return false;
    }
    *arr = std::move(kept);
    return atomic_write(path_, root.dump(2));
}

} // namespace falcon::desktop
