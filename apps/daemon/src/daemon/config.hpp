/**
 * @file config.hpp
 * @brief daemon.json 配置文件加载
 * @author Falcon Team
 * @date 2026-09-12
 *
 * 从 JSON 配置文件读取 daemon 配置并与命令行参数合并：
 * - 文件结构为 {"rpc": {...}, "daemon": {...}, "storage": {...}} 三节
 * - 只覆盖文件中出现的键，未出现的键保持调用方传入的值
 * - 优先级：命令行显式参数 > 配置文件 > 内置默认值
 *   （实现方式：先加载配置文件，再走既有的 argv 解析——CLI 分支只在
 *   参数显式给出时写入配置结构，天然覆盖文件值）
 */

#pragma once

#include "daemon/daemon.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace falcon::daemon::rpc {
struct JsonRpcServerConfig;  // 前置声明：本头文件不拖入 RPC/引擎头
}

namespace falcon::daemon {

/// 配置文件加载结果
struct ConfigLoadResult {
    bool ok = false;                     ///< 是否加载成功
    std::string error;                   ///< ok=false 时的失败原因
    std::vector<std::string> warnings;   ///< 非致命提示（未知键等）
};

/// 下载参数（daemon.json 的 "download" 节）。
/// optional 语义：文件中出现对应键才有值，未出现的键保持引擎默认
struct DownloadConfig {
    std::optional<std::size_t> max_concurrent_tasks;        ///< 全局并发任务数
    std::optional<std::uint64_t> max_overall_speed_limit;   ///< 全局总限速（字节/秒，0=不限）
};

/// P2SP 共享与 Rendezvous 接入配置（daemon.json 的 "p2sp" 节，设计
/// 文档 docs/developer/p2sp-network.md §16.5）。默认整体缺省 = share
/// 关闭（行为零变化）。`share.*` 全部可 SIGHUP 热更；`rendezvous.*`
/// 变化需重启（告警 restart required）。
struct P2spConfig {
    struct Share {
        bool enabled = false;             ///< 完成后公告开关（默认关）
        std::string mode = "standard";    ///< "standard"|"hash_only"（非法值告警保留 standard）
        bool one_way = false;             ///< 只消费不公告（§16.4 过滤链第 1 环）
        std::uint64_t ttl_s = 86400;      ///< 公告 TTL（秒，服务器侧钳 [3600, 604800]）
        std::uint64_t hash_delay_s = 0;   ///< 完成后延迟哈希（秒，错峰可选）
        bool announce_mirrors = true;     ///< 是否随 R1 公告 R2 镜像 URL
    };
    struct Rendezvous {
        std::string host = "127.0.0.1";   ///< Rendezvous 地址
        std::uint16_t port = 7800;        ///< Rendezvous 端口
        std::string server_token;         ///< 传输层 Bearer 令牌（空 = 服务器不鉴权）
        std::string group_token;          ///< 群组准入令牌（空 = 服务器不校验）
        std::string advertise_addr;       ///< 数据服务公告地址 ip:port（空 = direct=false）
        bool advertise_direct = true;     ///< 公告 direct 标记（NAT 后节点置 false）
    };
    Share share;
    Rendezvous rendezvous;
};

/// Web 端可浏览存储条目（"browse"."storages" 数组元素；字段语义见
/// rpc/browse_service.hpp 的 BrowseStorageDef——此处持纯数据，避免
/// config.hpp 拖入 RPC 头）
struct BrowseStorageEntry {
    std::string name;              ///< 唯一名（Web 端下拉选择键）
    std::string type;              ///< "webdav" | "s3"（其他值告警并跳过）
    std::string endpoint;          ///< webdav: http(s)://host[:port]/base；s3: 自定义端点（可空）
    std::string username;          ///< webdav 用户名
    std::string password;          ///< webdav 密码
    std::string access_key;        ///< s3 access key id
    std::string secret_key;        ///< s3 secret access key
    std::string region;            ///< s3 区域
    std::string bucket;            ///< s3 bucket
    int timeout_seconds = 10;      ///< 连接/请求超时（秒）
};

/// Web 端目录浏览配置（daemon.json 的 "browse" 节，todo NAS-011）。
/// 整节缺省 = 下载目录浏览关闭、无存储条目（行为零变化）；变化需重启
/// （SIGHUP 只告警——浏览根与浏览器实例缓存在服务构造期定型）
struct BrowseConfig {
    std::string downloads_dir;                 ///< 下载目录浏览根（空=禁用；"~/" 展开）
    std::vector<BrowseStorageEntry> storages;  ///< 已配置存储（缺 name/type 的条目告警跳过）
};

/// 资源搜索配置（daemon.json 的 "search" 节）。
/// 整节缺省 = 搜索关闭（falcon.search 报 -32603，不向第三方搜索站发
/// 任何外网请求）；enabled=true 才装配 SearchService 并注入 RPC。
/// engines_path 指向 engines.json（与桌面发现页同格式），空 = 默认
/// 配置目录下的 engines.json。变化需重启
struct SearchConfig {
    bool enabled = false;       ///< 搜索开关（默认关）
    std::string engines_path;   ///< engines.json 路径（空=默认；"~/" 展开）
};

/// 强身份门配置（daemon.json 的 "account" 节，ACC-SRV-006）。
/// 整节缺省 = 门不设岗（自报 `X-Falcon-Device` 照旧）；`url` 与
/// `service_token` 都非空才装配生产验签器。变化需重启
struct AccountGateConfig {
    std::string url;            ///< 账号服务地址（如 http://127.0.0.1:8340）
    std::string service_token;  ///< accountd `device.lookup_token`
    /// 本机已绑定设备表（空 = 取配置目录 falcon-account-devices.json）。
    /// 验签后的 daemon id 须在本表中才获准；`falcon.accountBind` 增删
    std::string devices_file;
    int timeout_ms = 3000;      ///< lookup 请求超时
};

/**
 * @brief 解析 JSON 配置文件并应用到配置结构上
 *
 * 文件中的值只覆盖对应键存在时才写入；路径值支持 "~/" 前缀展开。
 * 文件不存在或 JSON 非法时返回 ok=false（显式指定的配置文件出错应
 * 让进程退出，静默继续会掩盖错误）。
 *
 * 识别的键：
 * - rpc: enabled / host / port / secret / allow_origin_all
 * - daemon: run_as_daemon / pid_file / working_dir / log_file
 * - storage: task_db_path
 * - download: max_concurrent_tasks / max_overall_speed_limit
 * - mcp: enabled
 * - search: enabled / engines_path
 * - p2sp: share{enabled/mode/one_way/ttl_s/hash_delay_s/announce_mirrors} +
 *         rendezvous{host/port/server_token/group_token/advertise_addr/advertise_direct}
 * - account: url / service_token / timeout_ms（强身份门，ACC-SRV-006）
 * - browse: downloads_dir / storages[]{name/type/endpoint/username/password/
 *           access_key/secret_key/region/bucket/timeout_seconds}
 *
 * @param path 配置文件路径
 * @param rpc_config RPC 服务器配置（就地更新）
 * @param daemon_config 守护进程配置（就地更新）
 * @param task_db_path 任务数据库路径（就地更新）
 * @param enable_rpc 是否启用 RPC（就地更新）
 * @param run_as_daemon 是否守护化运行（就地更新）
 * @param download_config 下载参数（就地更新，optional 语义）
 * @param p2sp_config P2SP 共享/接入参数（就地更新，默认缺省 = 共享关）
 * @param browse_config Web 端目录浏览参数（就地更新，todo NAS-011）
 * @param account_gate_config 强身份门参数（就地更新，ACC-SRV-006）
 * @param search_config 资源搜索参数（就地更新）
 * @return ConfigLoadResult 加载结果；warnings 含未知键提示
 */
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
                                   SearchConfig& search_config);

/**
 * @brief 展开 "~/" 前缀为用户主目录（无前缀时原样返回）
 */
std::string expand_home_path(const std::string& path);

/**
 * @brief 默认配置文件路径（get_default_config_dir() + "/daemon.json"）
 */
std::string get_default_config_file();

} // namespace falcon::daemon
