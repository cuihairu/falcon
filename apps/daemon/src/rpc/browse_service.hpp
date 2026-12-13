#pragma once

/**
 * @file browse_service.hpp
 * @brief NAS Web 端目录浏览服务（todo NAS-011）
 *
 * 两个浏览面，同走既有 /jsonrpc token 闸门（falcon.listDir /
 * falcon.listStorages / falcon.listStorageDir 三个扩展方法）：
 * - 下载目录：本地文件系统，严格限制在配置的下载根内（词法归一 +
 *   weakly_canonical 前缀校验，防 `..`/符号链接逃逸）；
 * - 已配置存储：daemon.json "browse"."storages" 条目 → IResourceBrowser
 *   懒连接缓存（webdav / s3 / sftp；资源浏览器宏关闭时 construct 返回空 →
 *   报「存储浏览不可用」）。
 *
 * 所有入口线程安全（RPC 工作线程并发调用）：浏览器实例一把互斥串行
 * 全程（连接+列表）——一个浏览器实例一个 curl easy 句柄，perform 非可
 * 重入（桌面端 StorageService 同款纪律）。
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include <nlohmann/json.hpp>

#include "rpc_dispatch_result.hpp"

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace falcon {
class IResourceBrowser;
}

namespace falcon::daemon::rpc {

/// daemon.json "browse"."storages" 的一条存储定义（字段即 JSON 键）
struct BrowseStorageDef {
    std::string name;              ///< 唯一名（Web 端下拉选择键）
    std::string type;              ///< "webdav" | "s3" | "sftp" | "smb"（其他值告警并跳过）
    std::string endpoint;          ///< webdav: http(s)://host[:port]/base；s3: 自定义端点（可空=官方）；sftp: sftp://[user[:pass]@]host[:port][/base]；smb: smb://[domain;][user[:pass]@]host[:port]/share[/path]
    std::string username;          ///< webdav/sftp/smb 用户名
    std::string password;          ///< webdav/sftp/smb 密码
    std::string access_key;        ///< s3 access key id；sftp 复用为本机私钥路径（可空）
    std::string secret_key;        ///< s3 secret access key
    std::string region;            ///< s3 区域；smb 复用为域（可空）
    std::string bucket;            ///< s3 bucket
    int timeout_seconds = 10;      ///< 连接/请求超时（秒）
};

class BrowseService {
public:
    /// @param downloads_root 下载目录浏览根；空串 = 下载目录浏览禁用
    /// @param storages 已配置存储定义（同名者后者覆盖前者，解析期即去重）
    BrowseService(std::string downloads_root,
                  std::vector<BrowseStorageDef> storages = {});
    ~BrowseService();

    BrowseService(const BrowseService&) = delete;
    BrowseService& operator=(const BrowseService&) = delete;

    /// falcon.listDir params = [path]（token 已剥离）→
    /// {path, entries:[{name,type,size,mtime}]}，目录在前按名排序。
    /// 越界/不存在 → RpcDispatchFailure
    RpcDispatchOutcome list_downloads_dir(const nlohmann::json& params);

    /// falcon.listStorages params = [] → [{name,type}]（不含任何凭据）
    nlohmann::json list_storages(const nlohmann::json& params);

    /// falcon.listStorageDir params = [name, path] → 同 listDir 形状。
    /// 未知名 / 连接失败 / 列表失败 → RpcDispatchFailure
    RpcDispatchOutcome list_storage_dir(const nlohmann::json& params);

private:
    /// 连接缓存查找 + 懒建；返回空指针 = 资源浏览器宏关闭（不可用）
    falcon::IResourceBrowser* browser_for(const BrowseStorageDef& def,
                                          std::string& err);

    std::string downloads_root_;
    std::vector<BrowseStorageDef> storages_;
    std::mutex mutex_;  ///< 保护 browsers_（连接+列表全程串行）
    std::map<std::string, std::unique_ptr<falcon::IResourceBrowser>> browsers_;
};

} // namespace falcon::daemon::rpc
