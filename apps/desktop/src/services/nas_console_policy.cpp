/**
 * @file nas_console_policy.cpp
 * @brief UI-UX-010 Qt-free OpenWrt LuCI / fnOS 设备控制台契约实现
 */

#include "nas_console_policy.hpp"

#include <algorithm>
#include <cctype>
#include <set>

namespace falcon::desktop::nas_console_policy {
namespace {

std::string lower(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

bool starts_with_any(const std::string& path, const std::vector<std::string>& prefixes)
{
    for (const auto& prefix : prefixes) {
        if (path == prefix || (path.rfind(prefix, 0) == 0 && path.size() > prefix.size() &&
                               path[prefix.size()] == '/')) {
            return true;
        }
    }
    return false;
}

} // namespace

ConsoleKind classify(const std::string& protocol, const std::string& endpoint)
{
    const auto proto = lower(protocol);
    const auto url = lower(endpoint);
    if (proto.find("openwrt") != std::string::npos || proto.find("luci") != std::string::npos ||
        url.find("/luci") != std::string::npos) {
        return ConsoleKind::OpenWrtLuCI;
    }
    if (proto.find("falcon") != std::string::npos || proto.find("fnos") != std::string::npos ||
        proto.find("daemon") != std::string::npos) {
        return ConsoleKind::FalconNas;
    }
    return ConsoleKind::Unknown;
}

const std::vector<UciField>& uci_fields()
{
    static const std::vector<UciField> fields{
        {"enabled", "服务与存储", "启用服务"},
        {"download_dir", "服务与存储", "下载目录"},
        {"task_db_path", "服务与存储", "任务数据库路径"},
        {"log_file", "服务与存储", "日志文件"},
        {"max_concurrent", "传输限制", "并发任务数"},
        {"speed_limit", "传输限制", "全局下载限速（字节/秒）"},
        {"rpc_listen_host", "连接与访问", "RPC 监听地址"},
        {"rpc_port", "连接与访问", "RPC 端口"},
        {"rpc_secret", "连接与访问", "RPC 密钥"},
        {"allow_origin_all", "连接与访问", "允许任意来源跨域访问"},
        {"mcp_enabled", "连接与访问", "启用 MCP 端点"},
    };
    return fields;
}

const std::vector<std::string>& uci_groups()
{
    static const std::vector<std::string> groups{"服务与存储", "传输限制", "连接与访问"};
    return groups;
}

bool validate_uci_index(const std::vector<UciField>& candidates)
{
    if (candidates.size() != 11 || uci_groups().size() != 3) return false;
    std::set<std::string> names;
    std::set<std::string> seen_groups;
    for (const auto& field : candidates) {
        if (field.name.empty() || field.label.empty()) return false;
        if (!names.insert(field.name).second) return false;
        if (std::find(uci_groups().begin(), uci_groups().end(), field.group) ==
            uci_groups().end()) {
            return false;
        }
        seen_groups.insert(field.group);
    }
    return seen_groups.size() == uci_groups().size();
}

std::vector<std::string> uci_warnings(const UciConfig& config)
{
    std::vector<std::string> warnings;
    const std::vector<std::string> volatile_prefixes{"/tmp", "/var", "/overlay", "/dev/shm"};
    if (starts_with_any(config.download_dir, volatile_prefixes) ||
        starts_with_any(config.task_db_path, volatile_prefixes)) {
        warnings.emplace_back("当前路径可能位于内存盘，重启后文件可能丢失。");
    }
    const auto host = lower(config.rpc_listen_host);
    if ((host == "0.0.0.0" || host == "::") && config.rpc_secret.empty()) {
        warnings.emplace_back("监听外部接口且未设置密钥，请核对访问范围。");
    }
    if (config.rpc_port < 1 || config.rpc_port > 65535) {
        warnings.emplace_back("RPC 端口超出 1–65535 范围。");
    }
    if (config.max_concurrent < 0 || config.speed_limit < 0) {
        warnings.emplace_back("传输限制不能为负数。");
    }
    return warnings;
}

const std::vector<ConsoleScreen>& fnos_screens()
{
    static const std::vector<ConsoleScreen> screens{
        {"下载任务", true},
        {"历史记录", true},
        {"文件浏览", true},
        {"设备配对", true},
        {"断线重连与空队列", true},
        {"部署指南（Docker Compose 首次部署）", false},
    };
    return screens;
}

bool all_real_rpc_screens_backed(const std::vector<std::string>& implemented_methods)
{
    const std::vector<std::string> required{
        "falcon.task.active", "falcon.task.waiting", "falcon.task.stopped",
        "falcon.listDir",     "falcon.listStorages", "falcon.listStorageDir",
        "falcon.pairStatus",  "falcon.pairStart",    "falcon.pairCancel",
        "falcon.pairRemoveDevice",
    };
    for (const auto& method : required) {
        if (std::find(implemented_methods.begin(), implemented_methods.end(), method) ==
            implemented_methods.end()) {
            return false;
        }
    }
    return true;
}

Scenario scenario_from(bool service_running, bool rpc_ok, int active_tasks)
{
    if (!service_running) return Scenario::Stopped;
    if (!rpc_ok) return Scenario::RpcError;
    if (active_tasks <= 0) return Scenario::EmptyQueue;
    return Scenario::Running;
}

bool validate_console_endpoint(const std::string& endpoint, std::string* normalized)
{
    const auto pos = endpoint.find("://");
    if (pos == std::string::npos) return false;
    const auto scheme = lower(endpoint.substr(0, pos));
    if (scheme != "http" && scheme != "https") return false;
    const auto rest = endpoint.substr(pos + 3);
    const auto slash = rest.find_first_of("/?#");
    const auto raw_authority = rest.substr(0, slash);
    // 剔除用户凭据后再校验主机名，避免把口令带进控制台 URL
    const auto at = raw_authority.find_last_of('@');
    const auto authority = at == std::string::npos ? raw_authority : raw_authority.substr(at + 1);
    const auto host_end = authority.find_last_of(':');
    const auto host = host_end == std::string::npos ? authority : authority.substr(0, host_end);
    if (host.empty() || host.front() == '[' || host.find(' ') != std::string::npos) return false;
    if (host_end != std::string::npos) {
        const auto port = authority.substr(host_end + 1);
        if (port.empty() ||
            !std::all_of(port.begin(), port.end(),
                         [](unsigned char c) { return std::isdigit(c) != 0; })) {
            return false;
        }
    }
    if (normalized) {
        const auto clean = rest.substr(0, rest.find_first_of("?#"));
        const auto path_start = clean.find('/');
        *normalized = scheme + "://" + authority +
                      (path_start == std::string::npos ? std::string() : clean.substr(path_start));
    }
    return true;
}

} // namespace falcon::desktop::nas_console_policy
