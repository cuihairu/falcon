/**
 * @file browse_service.cpp
 * @brief NAS Web 端目录浏览服务实现——正文见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include "rpc/browse_service.hpp"

#include <falcon/resource_browser.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <utility>

namespace fs = std::filesystem;

namespace {

using json = nlohmann::json;

constexpr int kBrowseErrorCode = -32000;  ///< JSON-RPC server error 段起点

json browse_error(const std::string& message) {
    return json{{"error", json{{"code", kBrowseErrorCode},
                               {"message", message}}}};
}

/// 词法归一（解 "."/".." 与重复分隔符）；返回形如 "/a/b" 的 POSIX 风格
/// 相对路径（客户端视图路径统一以 "/" 为根，与存储浏览一致）
std::string normalize_rel_path(const std::string& raw) {
    if (raw.empty() || raw == "/") return "/";
    std::vector<std::string> parts;
    std::size_t begin = 0;
    while (begin < raw.size()) {
        auto slash = raw.find('/', begin);
        auto component = raw.substr(begin, slash - begin);
        if (component == "..") {
            if (!parts.empty()) parts.pop_back();  // 越根由调用方判空词法即可
        } else if (!component.empty() && component != ".") {
            parts.push_back(component);
        }
        if (slash == std::string::npos) break;
        begin = slash + 1;
    }
    if (parts.empty()) return "/";
    std::string joined;
    for (const auto& p : parts) joined += '/' + p;
    return joined;
}

/// candidate 必须落在 root 内（weakly_canonical 解符号链接后做前缀
/// 判定——词法归一挡不住 downloads 内指向外部的符号链接；根自身
/// 等值放行）
bool is_under_root(const fs::path& root, const fs::path& candidate) {
    std::error_code ec;
    auto canon_root = fs::weakly_canonical(root, ec);
    if (ec) return false;
    auto canon_path = fs::weakly_canonical(candidate, ec);
    if (ec) return false;
    auto root_str = canon_root.generic_string();
    auto path_str = canon_path.generic_string();
    if (path_str == root_str) return true;  // 根自身（列表首页）
    if (!root_str.empty() && root_str.back() != '/') root_str += '/';
    return path_str.rfind(root_str, 0) == 0;
}

/// file_time_type → 系统时钟 epoch 秒（C++17 无 clock_cast，走 now 差值
/// 折算——同一时刻取样，单调钟偏移近似可接受，目录列表展示用足够）
std::uint64_t mtime_seconds(const fs::directory_entry& entry) {
    std::error_code ec;
    auto ftime = entry.last_write_time(ec);
    if (ec) return 0;
    auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        ftime - fs::file_time_type::clock::now()
        + std::chrono::system_clock::now());
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(sys.time_since_epoch())
            .count());
}

/// 本地目录条目 → JSON 数组（目录在前、按名排序；大小/修改时间展示用）
json local_entries_json(const fs::path& dir) {
    json entries = json::array();
    for (const auto& item : fs::directory_iterator(dir)) {
        std::error_code ec;
        const bool is_dir = item.is_directory(ec);
        if (ec) continue;  // 权限/竞争下不可读条目直接跳过，不炸整单
        const std::uint64_t size = is_dir ? 0 : item.file_size(ec);
        entries.push_back(json{
            {"name", item.path().filename().generic_string()},
            {"type", is_dir ? "dir" : "file"},
            {"size", size},
            {"mtime", mtime_seconds(item)},
        });
    }
    std::sort(entries.begin(), entries.end(),
              [](const json& a, const json& b) {
                  const bool dir_a = a["type"].get<std::string>() == "dir";
                  const bool dir_b = b["type"].get<std::string>() == "dir";
                  if (dir_a != dir_b) return dir_a > dir_b;
                  return a["name"].get<std::string>()
                       < b["name"].get<std::string>();
              });
    return entries;
}

/// 远端条目 → JSON 数组（同 local 形状；modified_time 是字符串透传）
json remote_entries_json(const std::vector<falcon::RemoteResource>& items) {
    json entries = json::array();
    for (const auto& res : items) {
        entries.push_back(json{
            {"name", res.name},
            {"type", res.is_directory() ? "dir" : "file"},
            {"size", res.size},
            {"mtime", res.modified_time},
        });
    }
    std::sort(entries.begin(), entries.end(),
              [](const json& a, const json& b) {
                  const bool dir_a = a["type"].get<std::string>() == "dir";
                  const bool dir_b = b["type"].get<std::string>() == "dir";
                  if (dir_a != dir_b) return dir_a > dir_b;
                  return a["name"].get<std::string>()
                       < b["name"].get<std::string>();
              });
    return entries;
}

/// webdav endpoint → dav:// / davs:// 形式 URL（与桌面端
/// StorageService::build_connection_url 同一改写约定）
std::string webdav_url(const std::string& ep) {
    if (ep.empty()) return "";
    if (ep.rfind("webdavs://", 0) == 0 || ep.rfind("davs://", 0) == 0 ||
        ep.rfind("webdav://", 0) == 0 || ep.rfind("dav://", 0) == 0) {
        return ep;
    }
    if (ep.rfind("https://", 0) == 0) return "davs://" + ep.substr(8);
    if (ep.rfind("http://", 0) == 0) return "dav://" + ep.substr(7);
    return "dav://" + ep;
}

} // namespace

namespace falcon::daemon::rpc {

BrowseService::BrowseService(std::string downloads_root,
                             std::vector<BrowseStorageDef> storages)
    : downloads_root_(std::move(downloads_root)),
      storages_(std::move(storages)) {
    // 同名条目后者覆盖前者（Web 端下拉以 name 为键，重复名必然踩踏）
    std::vector<BrowseStorageDef> deduped;
    for (auto& def : storages_) {
        bool replaced = false;
        for (auto& existing : deduped) {
            if (existing.name == def.name) {
                existing = std::move(def);
                replaced = true;
                break;
            }
        }
        if (!replaced) deduped.push_back(std::move(def));
    }
    storages_ = std::move(deduped);
    storages_.erase(std::remove_if(storages_.begin(), storages_.end(),
                                   [](const BrowseStorageDef& def) {
                                       return def.name.empty()
                                           || (def.type != "webdav"
                                               && def.type != "s3"
                                               && def.type != "sftp"
                                               && def.type != "smb");
                                   }),
                    storages_.end());
}

BrowseService::~BrowseService() = default;

nlohmann::json BrowseService::list_downloads_dir(const nlohmann::json& params) {
    if (downloads_root_.empty()) {
        return browse_error("Download directory browsing is disabled");
    }
    if (!params.is_array() || params.empty() || !params[0].is_string()) {
        return json{{"error", json{{"code", -32602},
                                   {"message", "Invalid params"}}}};
    }
    const std::string rel = normalize_rel_path(params[0].get<std::string>());
    const fs::path target = fs::path(downloads_root_) / fs::path(rel).relative_path();
    if (!is_under_root(fs::path(downloads_root_), target)) {
        return browse_error("Path escapes download root");
    }
    std::error_code ec;
    if (!fs::is_directory(target, ec)) {
        return browse_error("Directory not found: " + rel);
    }
    json out{{"path", rel}, {"entries", nullptr}};
    try {
        out["entries"] = local_entries_json(target);
    } catch (const std::exception&) {
        return browse_error("Failed to list directory: " + rel);
    }
    return out;
}

nlohmann::json BrowseService::list_storages(const nlohmann::json& /*params*/) {
    json out = json::array();
    for (const auto& def : storages_) {
        // 只回显名与类型——凭据绝不进应答
        out.push_back(json{{"name", def.name}, {"type", def.type}});
    }
    return out;
}

falcon::IResourceBrowser* BrowseService::browser_for(
    const BrowseStorageDef& def, std::string& err) {
    // 全程串行（一个浏览器实例一个 curl easy 句柄，perform 非可重入——
    // 桌面端 StorageService::browser_mutex 同款纪律）
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = browsers_.find(def.name);
    if (it != browsers_.end()) return it->second.get();

    auto browser = falcon::BrowserFactory::create_browser(def.type);
    if (!browser) {
        err = "Storage browsing unavailable for type: " + def.type;
        return nullptr;
    }

    // URL 与 connect 选项按类型组装（与桌面端同一约定）
    std::string url;
    std::map<std::string, std::string> options;
    if (def.type == "webdav") {
        url = webdav_url(def.endpoint);
        options["username"] = def.username;
        options["password"] = def.password;
    } else if (def.type == "sftp") {
        // endpoint 即 sftp://[user[:pass]@]host[:port][/base] 形态
        // （可带内嵌凭据；options 显式传入优先）；username/password/
        // private_key 与桌面端 SFTP 节点同约定
        url = def.endpoint;
        options["username"] = def.username;
        options["password"] = def.password;
        options["private_key"] = def.access_key;
    } else if (def.type == "smb") {
        // endpoint 即 smb://[domain;][user[:pass]@]host[:port]/share[/path]
        // 形态；username/password/domain 与桌面端 SMB 节点同约定（域
        // 复用 region 字段）
        url = def.endpoint;
        options["username"] = def.username;
        options["password"] = def.password;
        options["domain"] = def.region;
    } else {  // s3（构造期已过滤非法类型）
        url = "s3://" + def.bucket;
        options["access_key_id"] = def.access_key;
        options["secret_access_key"] = def.secret_key;
        options["region"] = def.region;
        options["bucket"] = def.bucket;
        if (!def.endpoint.empty()) options["endpoint"] = def.endpoint;
    }
    options["timeout_seconds"] = std::to_string(def.timeout_seconds);

    if (!browser->connect(url, options)) {
        using falcon::ConnectionStatus;
        switch (browser->last_connection_status()) {
            case ConnectionStatus::AuthRejected:
                err = "Authentication rejected: " + def.name;
                break;
            case ConnectionStatus::Unreachable:
                err = "Storage unreachable: " + def.name;
                break;
            default:
                err = "Failed to connect storage: " + def.name;
                break;
        }
        return nullptr;
    }
    auto* raw = browser.get();
    browsers_.emplace(def.name, std::move(browser));
    return raw;
}

nlohmann::json BrowseService::list_storage_dir(const nlohmann::json& params) {
    if (!params.is_array() || params.size() < 2 || !params[0].is_string()
        || !params[1].is_string()) {
        return json{{"error", json{{"code", -32602},
                                   {"message", "Invalid params"}}}};
    }
    const std::string& name = params[0].get<std::string>();
    const std::string path = normalize_rel_path(params[1].get<std::string>());

    const BrowseStorageDef* def = nullptr;
    for (const auto& candidate : storages_) {
        if (candidate.name == name) {
            def = &candidate;
            break;
        }
    }
    if (!def) {
        return browse_error("Unknown storage: " + name);
    }

    std::string err;
    falcon::IResourceBrowser* browser = browser_for(*def, err);
    if (!browser) return browse_error(err);

    std::vector<falcon::RemoteResource> items;
    {
        // 列表同样在互斥内（同一把锁覆盖连接与后续调用）
        std::lock_guard<std::mutex> lock(mutex_);
        items = browser->list_directory(path);
    }
    if (items.empty()) {
        // 浏览器失败与空目录同形（返回空向量）——exists 探测区分：
        // 不存在才报错，真空目录照常回空列表
        std::lock_guard<std::mutex> lock(mutex_);
        if (!browser->exists(path)) {
            return browse_error("Failed to list directory: " + path);
        }
    }
    json out{{"path", path}, {"entries", remote_entries_json(items)}};
    return out;
}

} // namespace falcon::daemon::rpc
