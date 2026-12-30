/**
 * @file nas_console_policy.hpp
 * @brief UI-UX-010 Qt-free OpenWrt LuCI / fnOS 设备控制台契约与诚实边界
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace falcon::desktop::nas_console_policy {

enum class ConsoleKind { FalconNas, OpenWrtLuCI, Unknown };

enum class Scenario { Running, Stopped, RpcError, EmptyQueue };

struct UciField {
    std::string name;
    std::string group;
    std::string label;
};

struct UciConfig {
    bool enabled = false;
    std::string download_dir = "/mnt/downloads";
    std::string task_db_path = "/etc/falcon/tasks.db";
    std::string log_file;
    int max_concurrent = 5;
    std::int64_t speed_limit = 0;
    std::string rpc_listen_host = "127.0.0.1";
    int rpc_port = 6800;
    std::string rpc_secret;
    bool allow_origin_all = false;
    bool mcp_enabled = false;
};

struct ConsoleScreen {
    std::string name;
    bool backed_by_real_rpc;
};

/// 按节点真实协议与端点分类，不凭界面文案猜测设备类型
ConsoleKind classify(const std::string& protocol, const std::string& endpoint);

/// OpenWrt LuCI 11 个 UCI 字段，按「服务与存储 / 传输限制 / 连接与访问」三组
const std::vector<UciField>& uci_fields();
const std::vector<std::string>& uci_groups();
bool validate_uci_index(const std::vector<UciField>& candidates = uci_fields());

/// 仅依据真实 UCI 值给出风险提示，不替用户自动改配置
std::vector<std::string> uci_warnings(const UciConfig& config);

/// fnOS 原型六项界面/场景：标明哪些有真实 RPC 支撑，哪些是演示说明
const std::vector<ConsoleScreen>& fnos_screens();
bool all_real_rpc_screens_backed(const std::vector<std::string>& implemented_methods);

Scenario scenario_from(bool service_running, bool rpc_ok, int active_tasks);

/// 仅允许 http/https 且有主机名的控制台地址；剔除凭据、query、fragment
bool validate_console_endpoint(const std::string& endpoint, std::string* normalized = nullptr);

} // namespace falcon::desktop::nas_console_policy
