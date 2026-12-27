#include "rpc/mcp_server.hpp"

#include <algorithm>
#include <iomanip>
#include <random>
#include <set>
#include <sstream>
#include <utility>

namespace falcon::daemon::rpc {

namespace {

using json = nlohmann::json;

/// 会话表容量上限：超限 FIFO 淘汰最旧会话（有界，防无界增长）。
constexpr std::size_t kMaxSessions = 64;

/// 版本协商支持集（MCP 规范版本）；不认识/缺失时回应默认版本。
constexpr const char* kSupportedVersions[] = {"2025-06-18", "2025-03-26"};
constexpr const char* kDefaultProtocolVersion = "2025-06-18";

// ---- JSON-RPC 2.0 信封 ----

json rpc_result(const json& id, json result) {
    json r = json::object();
    r["jsonrpc"] = "2.0";
    r["id"] = id;
    r["result"] = std::move(result);
    return r;
}

json rpc_error(const json& id, int code, std::string message) {
    json e = json::object();
    e["code"] = code;
    e["message"] = std::move(message);
    json r = json::object();
    r["jsonrpc"] = "2.0";
    r["id"] = id;
    r["error"] = std::move(e);
    return r;
}

// ---- 响应辅助 ----

McpServer::Response json_response(int status, std::string status_text,
                                  const json& payload) {
    McpServer::Response r;
    r.status_code = status;
    r.status_text = std::move(status_text);
    r.body = payload.dump();
    r.headers["Content-Type"] = "application/json";
    return r;
}

McpServer::Response empty_response(int status, std::string status_text) {
    McpServer::Response r;
    r.status_code = status;
    r.status_text = std::move(status_text);
    return r;
}

McpServer::Response method_not_allowed() {
    McpServer::Response r = json_response(
        405, "Method Not Allowed",
        json{{"error", "method not allowed; use POST (JSON-RPC) or DELETE (session teardown)"}});
    r.headers["Allow"] = "POST, DELETE";
    return r;
}

McpServer::Response session_not_found() {
    return json_response(404, "Not Found",
                         json{{"error", "unknown or expired MCP session; re-initialize"}});
}

// ---- tools/call 翻译层 ----

/// 参数形状错误：协议层 -32602（JSON-RPC error，不进 result.isError）。
struct ProtocolError {
    int code;
    std::string message;
};

[[noreturn]] void throw_invalid(std::string message) {
    throw ProtocolError{-32602, std::move(message)};
}

/// 语义性参数错误（白名单外键/别名冲突）：业务错误形状，
/// 由 wrap_tool_result 映射为 MCP result.isError。
RpcDispatchFailure business_error(std::string message) {
    return {1, std::move(message)};
}

json slice_array(const json& arr, int64_t offset, int64_t limit) {
    json out = json::array();
    const int64_t n = static_cast<int64_t>(arr.size());
    for (int64_t i = offset; i < n && static_cast<int64_t>(out.size()) < limit; ++i)
        out.push_back(arr[static_cast<std::size_t>(i)]);
    return out;
}

/// 显式业务失败 → MCP result {isError:true, content:[text ...]}；
/// 成功 → {content:[text], structuredContent: 结果}。
json wrap_tool_result(RpcDispatchOutcome&& outcome) {
    if (auto* failure = std::get_if<RpcDispatchFailure>(&outcome)) {
        json content = json::array();
        json item = json::object();
        item["type"] = "text";
        item["text"] = "Error(" + std::to_string(failure->code) + "): " + failure->message;
        content.push_back(std::move(item));
        json r = json::object();
        r["content"] = std::move(content);
        r["isError"] = true;
        return r;
    }
    auto dispatched = std::get<json>(std::move(outcome));
    std::string text = dispatched.is_string() ? dispatched.get<std::string>()
                                              : dispatched.dump();
    json content = json::array();
    json item = json::object();
    item["type"] = "text";
    item["text"] = text;
    content.push_back(std::move(item));
    json r = json::object();
    r["content"] = std::move(content);
    r["structuredContent"] = std::move(dispatched);
    return r;
}

/// addUri 的 per-download 选项透传白名单（RPC 键位，设计文档 §3）。
const std::set<std::string>& allowed_add_uri_options() {
    static const std::set<std::string> kAllowed = {
        "dir", "out", "header", "user-agent", "referer",
        "max-connection-per-server", "min-split-size", "check-certificate",
        "split", "continue", "max-download-limit",
        "allow-overwrite", "auto-file-renaming", "certificate", "private-key",
        "seed-ratio", "seed-time", "file-allocation", "conditional-get"};
    return kAllowed;
}

/// 工具名 → Falcon 方法翻译（设计文档 §3 翻译表）。
/// 参数形状错误抛 ProtocolError；语义性参数错误与 dispatch 业务错误
/// 以 RpcDispatchFailure 返回（调用方包成 result.isError）。
RpcDispatchOutcome translate_tool_call(const std::string& tool, const json& args,
                                       const McpServer::DispatchFn& dispatch) {
    auto require_string = [&](const char* key) {
        auto it = args.find(key);
        if (it == args.end() || !it->is_string())
            throw_invalid(std::string("Invalid params: '") + key + "' (string) is required");
        return it->get<std::string>();
    };

    if (tool == "falcon_add_download") {
        auto urls_it = args.find("urls");
        if (urls_it == args.end() || !urls_it->is_array() || urls_it->empty())
            throw_invalid("Invalid params: 'urls' must be a non-empty array of strings");
        for (const auto& u : *urls_it)
            if (!u.is_string())
                throw_invalid("Invalid params: 'urls' must be a non-empty array of strings");

        const bool has_dir = args.contains("output_dir");
        const bool has_out = args.contains("filename");
        if (has_dir && !args.at("output_dir").is_string())
            throw_invalid("Invalid params: 'output_dir' must be a string");
        if (has_out && !args.at("filename").is_string())
            throw_invalid("Invalid params: 'filename' must be a string");

        json extra = json::object();
        if (auto e = args.find("options"); e != args.end()) {
            if (!e->is_object())
                throw_invalid("Invalid params: 'options' must be an object");
            extra = *e;
        }
        for (const auto& entry : extra.items()) {
            if (entry.key() == "dir" && has_dir)
                return business_error("Conflicting arguments: output_dir and options.dir");
            if (entry.key() == "out" && has_out)
                return business_error("Conflicting arguments: filename and options.out");
            if (!allowed_add_uri_options().count(entry.key()))
                return business_error("Unsupported option: " + entry.key());
        }
        json options = extra;
        if (has_dir) options["dir"] = args.at("output_dir");
        if (has_out) options["out"] = args.at("filename");
        return dispatch("falcon.task.create", json::array({*urls_it, options}));
    }

    if (tool == "falcon_list_tasks") {
        std::string status = "all";
        if (auto s = args.find("status"); s != args.end()) {
            if (!s->is_string())
                throw_invalid("Invalid params: 'status' must be one of active|waiting|stopped|all");
            const std::string v = s->get<std::string>();
            if (v != "active" && v != "waiting" && v != "stopped" && v != "all")
                throw_invalid("Invalid params: 'status' must be one of active|waiting|stopped|all");
            status = v;
        }
        int64_t limit = 50;
        int64_t offset = 0;
        for (const auto& [key, target] :
             std::initializer_list<std::pair<const char*, int64_t*>>{
                 {"limit", &limit}, {"offset", &offset}}) {
            auto it = args.find(key);
            if (it == args.end()) continue;
            if (!it->is_number_integer() || it->get<int64_t>() < 0)
                throw_invalid(std::string("Invalid params: '") + key +
                              "' must be a non-negative integer");
            *target = it->get<int64_t>();
        }

        json tasks = json::array();
        std::optional<RpcDispatchFailure> failure;
        auto append = [&](RpcDispatchOutcome outcome) {
            if (auto* err = std::get_if<RpcDispatchFailure>(&outcome)) {
                failure = std::move(*err);
                return;
            }
            auto r = std::get<json>(std::move(outcome));
            if (!r.is_array()) {
                failure = business_error("Unexpected non-array response from daemon query");
                return;
            }
            for (auto& t : r) tasks.push_back(std::move(t));
        };
        if (status == "active") {
            append(dispatch("falcon.task.active", json::array()));
        } else if (status == "waiting") {
            append(dispatch("falcon.task.waiting", json::array({offset, limit})));
        } else if (status == "stopped") {
            append(dispatch("falcon.task.stopped", json::array({offset, limit})));
        } else {  // all：三队列合并后统一切片
            append(dispatch("falcon.task.active", json::array()));
            if (!failure)
                append(dispatch("falcon.task.waiting", json::array({0, 100000})));
            if (!failure)
                append(dispatch("falcon.task.stopped", json::array({0, 100000})));
        }
        if (failure)
            return std::move(*failure);
        const int64_t total = static_cast<int64_t>(tasks.size());
        if (status == "all" || status == "active")
            tasks = slice_array(tasks, offset, limit);
        json r = json::object();
        r["tasks"] = std::move(tasks);
        r["total"] = total;
        return r;
    }

    if (tool == "falcon_get_task")
        return dispatch("falcon.task.get", json::array({require_string("gid")}));
    if (tool == "falcon_pause_task")
        return dispatch("falcon.task.pause", json::array({require_string("gid")}));
    if (tool == "falcon_resume_task")
        return dispatch("falcon.task.resume", json::array({require_string("gid")}));
    if (tool == "falcon_get_task_files")
        return dispatch("falcon.task.files", json::array({require_string("gid")}));
    if (tool == "falcon_pause_all")
        return dispatch("falcon.task.pauseAll", json::array());
    if (tool == "falcon_resume_all")
        return dispatch("falcon.task.resumeAll", json::array());
    if (tool == "falcon_get_global_stats")
        return dispatch("falcon.daemon.stats", json::array());

    // 键位白名单不在翻译层重复：changeGlobalOption 对未知键/非法值
    // 自带业务错误（"Option not supported"/"Invalid option value"），
    // 经 wrap_tool_result 映射 isError 即可——薄适配原则。
    if (tool == "falcon_get_global_option")
        return dispatch("falcon.daemon.options", json::array());
    if (tool == "falcon_set_global_option") {
        auto o = args.find("options");
        if (o == args.end() || !o->is_object())
            throw_invalid("Invalid params: 'options' (object) is required");
        return dispatch("falcon.daemon.configure", json::array({*o}));
    }
    if (tool == "falcon_stop_seeding")
        return dispatch("falcon.stopSeeding", json::array({require_string("gid")}));

    if (tool == "falcon_remove_task") {
        const std::string gid = require_string("gid");

        if (args.contains("force"))
            throw_invalid("Invalid params: unsupported option 'force'");
        return dispatch("falcon.task.cancel",
                        json::array({gid}));
    }

    // ---- 设备面工具（DDC-005c）：配对 / 连接状态 / 传送 ----
    // 薄适配：工具参数 → falcon.* 位置参数的形状翻译；业务形状校验与
    // 结果/错误全部在服务层原样透传（-32602/-32000 经 wrap_tool_result
    // 映射 isError），工具返回与 JSON-RPC 逐字段一致。
    if (tool == "falcon_pair_start")
        return dispatch("falcon.pairStart", json::array());
    if (tool == "falcon_pair_status")
        return dispatch("falcon.pairStatus", json::array());
    if (tool == "falcon_pair_enter") {
        return dispatch("falcon.pairEnter",
                        json::array({require_string("code"),
                                     require_string("endpoint")}));
    }
    if (tool == "falcon_connection_status") {
        json params = json::array();
        if (auto it = args.find("device_id"); it != args.end()) {
            if (!it->is_string())
                throw_invalid("Invalid params: 'device_id' must be a string");
            params.push_back(*it);
        }
        return dispatch("falcon.connectionStatus", std::move(params));
    }
    if (tool == "falcon_connection_probe") {
        auto port = args.find("port");
        if (port == args.end() || !port->is_number_integer())
            throw_invalid("Invalid params: 'port' (integer) is required");
        const int port_num = port->get<int>();
        if (port_num <= 0 || port_num > 65535)
            throw_invalid("Invalid params: 'port' must be 1-65535");
        return dispatch("falcon.connectionProbe",
                        json::array({require_string("device_id"),
                                     require_string("host"),
                                     std::to_string(port_num)}));
    }
    if (tool == "falcon_transfer_submit")
        return dispatch("falcon.transferSubmit",
                        json::array({require_string("device_id"),
                                     require_string("path")}));
    if (tool == "falcon_transfer_status") {
        json params = json::array();
        if (auto it = args.find("transfer_id"); it != args.end()) {
            if (!it->is_string())
                throw_invalid("Invalid params: 'transfer_id' must be a string");
            params.push_back(*it);
        }
        return dispatch("falcon.transferStatus", std::move(params));
    }
    if (tool == "falcon_transfer_cancel")
        return dispatch("falcon.transferCancel",
                        json::array({require_string("transfer_id")}));
    if (tool == "falcon_search") {
        // falcon.search 的薄翻译：keyword 必填，可选过滤项组成 options 对象。
        // 搜索未启用（daemon.json search.enabled=false）时由 falcon.search
        // 侧报业务错误（isError），不向第三方搜索站发任何请求。
        const std::string keyword = require_string("query");
        if (keyword.empty())
            throw_invalid("Invalid params: 'query' must be a non-empty string");
        json options = json::object();
        for (const auto& key : {"category", "sort_by"}) {
            if (auto it = args.find(key); it != args.end()) {
                if (!it->is_string())
                    throw_invalid(std::string("Invalid params: '") + key + "' must be a string");
                options[key] = *it;
            }
        }
        for (const auto& key : {"limit", "min_seeds", "page"}) {
            if (auto it = args.find(key); it != args.end()) {
                if (!it->is_number_integer())
                    throw_invalid(std::string("Invalid params: '") + key + "' must be an integer");
                options[key] = *it;
            }
        }
        if (auto it = args.find("sort_desc"); it != args.end()) {
            if (!it->is_boolean())
                throw_invalid("Invalid params: 'sort_desc' must be a boolean");
            options["sort_desc"] = *it;
        }
        if (auto it = args.find("scopes"); it != args.end()) {
            if (!it->is_array())
                throw_invalid("Invalid params: 'scopes' must be an array");
            for (const auto& s : *it) {
                if (!s.is_string() || (s.get<std::string>() != "network" &&
                                       s.get<std::string>() != "local" &&
                                       s.get<std::string>() != "cloud"))
                    throw_invalid(
                        "Invalid params: 'scopes' must be a subset of "
                        "[\"network\",\"local\",\"cloud\"]");
            }
            options["scopes"] = *it;
        }
        return dispatch("falcon.search",
                        json::array({keyword, std::move(options)}));
    }

    // 兜底（handle_request 已先验白名单，正常到不了这里）
    throw_invalid("Unknown tool: " + tool);
}

bool is_known_tool(const std::string& name) {
    static const std::set<std::string> kTools = {
        "falcon_add_download",      "falcon_list_tasks",
        "falcon_get_task",          "falcon_pause_task",
        "falcon_resume_task",       "falcon_remove_task",
        "falcon_pause_all",         "falcon_resume_all",
        "falcon_get_global_stats",  "falcon_get_task_files",
        "falcon_get_global_option", "falcon_set_global_option",
        "falcon_stop_seeding",      "falcon_pair_start",
        "falcon_pair_status",       "falcon_pair_enter",
        "falcon_connection_status", "falcon_connection_probe",
        "falcon_transfer_submit",   "falcon_transfer_status",
        "falcon_transfer_cancel",   "falcon_search"};
    return kTools.count(name) != 0;
}

} // namespace

// ---- 会话表 ----

bool McpServer::session_valid(const std::string& session_id) {
    std::lock_guard<std::mutex> lock(sessions_mutex_);
    return std::find(sessions_.begin(), sessions_.end(), session_id) != sessions_.end();
}

void McpServer::insert_session(std::string session_id) {
    std::lock_guard<std::mutex> lock(sessions_mutex_);
    if (sessions_.size() >= kMaxSessions)
        sessions_.pop_front();
    sessions_.push_back(std::move(session_id));
}

void McpServer::remove_session(const std::string& session_id) {
    std::lock_guard<std::mutex> lock(sessions_mutex_);
    sessions_.erase(std::remove(sessions_.begin(), sessions_.end(), session_id),
                    sessions_.end());
}

std::string McpServer::new_session_id() {
    // 32 hex 字符（128 bit 随机），mt19937_64 × 2
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (int i = 0; i < 2; ++i)
        oss << std::setw(16) << rng();
    return oss.str();
}

// ---- 请求处理 ----

std::optional<McpServer::Response> McpServer::check_auth(
    const Request& req, const std::string& auth_secret) {
    // 认证先于一切路由：未配 secret 时认证不可能成立，端点整体拒绝；
    // 配置了 secret 时要求 Authorization: Bearer <secret>。
    if (auth_secret.empty())
        return json_response(
            403, "Forbidden",
            json{{"error", "mcp endpoint requires rpc.secret to be configured"}});

    static const std::string kBearer = "Bearer ";
    std::string presented;
    if (auto it = req.headers.find("authorization"); it != req.headers.end())
        presented = it->second;
    if (presented.compare(0, kBearer.size(), kBearer) != 0 ||
        presented.substr(kBearer.size()) != auth_secret) {
        McpServer::Response r =
            json_response(401, "Unauthorized", json{{"error", "unauthorized"}});
        r.headers["WWW-Authenticate"] = "Bearer";
        return r;
    }
    return std::nullopt;
}

McpServer::Response McpServer::validate_sse_request(
    const Request& req, const std::string& auth_secret) {
    if (auto denied = check_auth(req, auth_secret))
        return std::move(*denied);
    // 会话校验与 POST/DELETE 同语义：缺失/未知/过期一律 404（host 侧
    // 收到后重新 initialize）
    auto sid = req.headers.find("mcp-session-id");
    if (sid == req.headers.end() || !session_valid(sid->second))
        return session_not_found();
    return McpServer::Response{};  // 准入；流式响应头由 JsonRpcServer 直写
}

McpServer::Response McpServer::handle_request(const Request& req,
                                              const std::string& auth_secret,
                                              const DispatchFn& dispatch) {
    if (auto denied = check_auth(req, auth_secret))
        return std::move(*denied);

    // HTTP 方法路由：POST（JSON-RPC 请求/通知）与 DELETE（会话拆除）。
    // GET（SSE 流）在进入本函数之前由 JsonRpcServer 拦截走
    // validate_sse_request 准入 + 连接线程流循环；其余方法仍拒绝。
    if (req.method != "POST" && req.method != "DELETE")
        return method_not_allowed();

    if (req.method == "DELETE") {
        auto sid = req.headers.find("mcp-session-id");
        if (sid == req.headers.end() || !session_valid(sid->second))
            return session_not_found();
        remove_session(sid->second);
        return empty_response(204, "No Content");
    }

    // ---- POST：JSON-RPC 解析（批次明确拒绝，不逐条处理） ----
    json parsed = json::parse(req.body, nullptr, /*allow_exceptions=*/false);
    if (parsed.is_discarded())
        return json_response(400, "Bad Request",
                             rpc_error(json(nullptr), -32700, "Parse error"));
    if (parsed.is_array())
        return json_response(
            400, "Bad Request",
            rpc_error(json(nullptr), -32600, "Invalid Request: batch requests not supported"));
    if (!parsed.is_object())
        return json_response(200, "OK",
                             rpc_error(json(nullptr), -32600, "Invalid Request"));

    const json id = parsed.contains("id") ? parsed.at("id") : json(nullptr);
    const bool notification = id.is_null();
    if (!parsed.contains("method") || !parsed.at("method").is_string()) {
        if (notification)
            return empty_response(202, "Accepted");
        return json_response(200, "OK",
                             rpc_error(id, -32600, "Invalid Request: missing method"));
    }
    const std::string method = parsed.at("method").get<std::string>();
    json params = json::object();
    if (auto p = parsed.find("params"); p != parsed.end() && p->is_object())
        params = *p;

    // initialize 忽略请求携带的会话头，总是新建会话（MCP 规范）。
    if (method == "initialize") {
        std::string negotiated = kDefaultProtocolVersion;
        if (auto v = params.find("protocolVersion");
            v != params.end() && v->is_string()) {
            for (const char* supported : kSupportedVersions)
                if (v->get<std::string>() == supported)
                    negotiated = supported;
        }
        std::string sid = new_session_id();
        insert_session(sid);

        json caps = json::object();
        caps["tools"] = json::object();
        json info = json::object();
        info["name"] = "falcon";
        info["version"] = mcp_server_version();
        json result = json::object();
        result["protocolVersion"] = negotiated;
        result["capabilities"] = std::move(caps);
        result["serverInfo"] = std::move(info);

        McpServer::Response r = json_response(200, "OK", rpc_result(id, std::move(result)));
        r.headers["Mcp-Session-Id"] = std::move(sid);
        return r;
    }

    // 其余方法要求有效会话
    auto sid = req.headers.find("mcp-session-id");
    if (sid == req.headers.end() || !session_valid(sid->second))
        return session_not_found();

    // 通知（无 id / id null）一律受理不执行：工具面无服务器→客户端
    // 资源更新，客户端通知没有可落的语义。
    if (notification)
        return empty_response(202, "Accepted");

    if (method == "ping")
        return json_response(200, "OK", rpc_result(id, json::object()));
    if (method == "tools/list")
        return json_response(200, "OK",
                             rpc_result(id, json{{"tools", mcp_tools_manifest()}}));
    if (method == "tools/call") {
        auto name_it = params.find("name");
        if (name_it == params.end() || !name_it->is_string())
            return json_response(
                200, "OK",
                rpc_error(id, -32602, "Invalid params: 'name' (string) is required"));
        const std::string tool = name_it->get<std::string>();
        json args = json::object();
        if (auto a = params.find("arguments"); a != params.end()) {
            if (!a->is_object())
                return json_response(
                    200, "OK",
                    rpc_error(id, -32602, "Invalid params: 'arguments' must be an object"));
            args = *a;
        }
        if (!is_known_tool(tool))
            return json_response(200, "OK",
                                 rpc_error(id, -32602, "Unknown tool: " + tool));
        try {
            auto business = translate_tool_call(tool, args, dispatch);
            return json_response(200, "OK",
                                 rpc_result(id, wrap_tool_result(std::move(business))));
        } catch (const ProtocolError& e) {
            return json_response(200, "OK", rpc_error(id, e.code, e.message));
        }
    }
    return json_response(200, "OK", rpc_error(id, -32601, "Method not found"));
}

// ---- 工具清单（静态数据；描述英文，注释中文） ----

nlohmann::json mcp_tools_manifest() {
    auto tool = [](std::string name, std::string description, json properties,
                   json required, json annotations) {
        json schema = json::object();
        schema["type"] = "object";
        schema["properties"] = std::move(properties);
        schema["required"] = std::move(required);
        schema["additionalProperties"] = false;
        json t = json::object();
        t["name"] = std::move(name);
        t["description"] = std::move(description);
        t["inputSchema"] = std::move(schema);
        t["annotations"] = std::move(annotations);
        return t;
    };

    auto prop = [](std::string type, std::string description) {
        json p = json::object();
        p["type"] = std::move(type);
        p["description"] = std::move(description);
        return p;
    };

    return json::array({
        tool(
            "falcon_add_download",
            "Add a download task to the Falcon daemon. Returns the new task id (gid). "
            "Downloads run asynchronously: poll falcon_get_task with the gid until "
            "status is \"complete\".",
            [&] {
                json p = json::object();
                json urls = json::object();
                urls["type"] = "array";
                urls["items"] = json{{"type", "string"}};
                urls["description"] =
                    "Download URIs (http/https/ftp/sftp/magnet or any supported scheme).";
                p["urls"] = std::move(urls);
                p["output_dir"] =
                    prop("string", "Directory to save the file to (dir option).");
                p["filename"] = prop("string", "File name for the download (out option).");
                p["options"] = prop(
                    "object",
                    "Extra per-download options (Falcon RPC keys). Allowed keys: dir, out, "
                    "header, user-agent, referer, max-connection-per-server, "
                    "min-split-size, check-certificate, split, continue, "
                    "max-download-limit, allow-overwrite, auto-file-renaming, "
                    "certificate, private-key, seed-ratio, seed-time, "
                    "file-allocation, conditional-get (last two are "
                    "stored as task options).");
                return p;
            }(),
            json::array({"urls"}),
            json{{"title", "Add download"}, {"readOnlyHint", false}, {"openWorldHint", false}}),

        tool(
            "falcon_list_tasks",
            "List download tasks with a progress snapshot. status selects the queue: "
            "active, waiting, stopped, or all (default).",
            [&] {
                json p = json::object();
                json status = json::object();
                status["type"] = "string";
                status["enum"] = json::array({"active", "waiting", "stopped", "all"});
                status["description"] = "Which queue to list (default all).";
                p["status"] = std::move(status);
                json limit = prop("integer", "Maximum number of tasks to return (default 50).");
                limit["minimum"] = 0;
                p["limit"] = std::move(limit);
                json offset = prop("integer", "Skip the first offset tasks (default 0).");
                offset["minimum"] = 0;
                p["offset"] = std::move(offset);
                return p;
            }(),
            json::array(),
            json{{"title", "List tasks"}, {"readOnlyHint", true}, {"openWorldHint", false}}),

        tool(
            "falcon_get_task",
            "Get detailed status of one task by gid: progress, byte counts (with "
            "explicit _bytes suffixes), speed, and error message on failure.",
            [&] {
                json p = json::object();
                p["gid"] = prop("string", "Task id returned by falcon_add_download.");
                return p;
            }(),
            json::array({"gid"}),
            json{{"title", "Get task status"}, {"readOnlyHint", true}, {"openWorldHint", false}}),

        tool(
            "falcon_pause_task",
            "Pause one task by gid. Failed or completed tasks cannot be paused.",
            [&] {
                json p = json::object();
                p["gid"] = prop("string", "Task id to pause.");
                return p;
            }(),
            json::array({"gid"}),
            json{{"title", "Pause task"}, {"readOnlyHint", false}, {"openWorldHint", false}}),

        tool(
            "falcon_resume_task",
            "Resume a paused task by gid.",
            [&] {
                json p = json::object();
                p["gid"] = prop("string", "Task id to resume.");
                return p;
            }(),
            json::array({"gid"}),
            json{{"title", "Resume task"}, {"readOnlyHint", false}, {"openWorldHint", false}}),

        tool(
            "falcon_remove_task",
            "Cancel a download task by gid.",
            [&] {
                json p = json::object();
                p["gid"] = prop("string", "Task id to remove.");
                return p;
            }(),
            json::array({"gid"}),
            json{{"title", "Remove task"},
                 {"readOnlyHint", false},
                 {"destructiveHint", true},
                 {"openWorldHint", false}}),

        tool("falcon_pause_all", "Pause every active task.", json::object(),
             json::array(),
             json{{"title", "Pause all tasks"},
                  {"readOnlyHint", false},
                  {"destructiveHint", true},
                  {"openWorldHint", false}}),

        tool("falcon_resume_all", "Resume every paused task.", json::object(),
             json::array(),
             json{{"title", "Resume all tasks"}, {"readOnlyHint", false}, {"openWorldHint", false}}),

        tool(
            "falcon_get_global_stats",
            "Get global transfer statistics: active/waiting/stopped task counts and "
            "overall download/upload speed (bytes per second).",
            json::object(), json::array(),
            json{{"title", "Get global stats"}, {"readOnlyHint", true}, {"openWorldHint", false}}),

        tool(
            "falcon_get_task_files",
            "List the files of a task: path, total size and completed bytes "
            "(fields carry explicit _bytes suffixes).",
            [&] {
                json p = json::object();
                p["gid"] = prop("string", "Task id to inspect.");
                return p;
            }(),
            json::array({"gid"}),
            json{{"title", "Get task files"}, {"readOnlyHint", true}, {"openWorldHint", false}}),

        tool("falcon_get_global_option",
             "Get daemon global options: max-overall-download-limit and "
             "max-overall-upload-limit (bytes per "
             "second as a string, \"0\" = unlimited), max-concurrent-downloads "
             "and dir (\"\": Falcon picks the output directory per download).",
             json::object(), json::array(),
             json{{"title", "Get global options"},
                  {"readOnlyHint", true},
                  {"openWorldHint", false}}),

        tool(
            "falcon_set_global_option",
            "Change daemon global options (Falcon RPC keys). Supported keys: "
            "max-overall-download-limit and max-overall-upload-limit (string, "
            "bytes per second; \"0\" or "
            "\"none\" = unlimited) and max-concurrent-downloads (integer). "
            "Returns \"OK\" on success; unsupported keys or invalid values fail.",
            [&] {
                json p = json::object();
                p["options"] = prop("object",
                                    "Options to change: max-overall-download-limit, "
                                    "max-overall-upload-limit "
                                    "or max-concurrent-downloads.");
                return p;
            }(),
            json::array({"options"}),
            json{{"title", "Set global options"},
                 {"readOnlyHint", false},
                 {"openWorldHint", false}}),

        tool(
            "falcon_stop_seeding",
            "Stop seeding for a completed BitTorrent task. The stop is sticky: it "
            "survives pause/resume until the task is removed. Fails if the task "
            "is not currently seeding.",
            [&] {
                json p = json::object();
                p["gid"] = prop("string", "Task id to stop seeding for.");
                return p;
            }(),
            json::array({"gid"}),
            json{{"title", "Stop seeding"},
                 {"readOnlyHint", false},
                 {"openWorldHint", false}}),

        // ---- 设备面（DDC-005c）：配对 / 连接状态 / 传送 ----
        tool("falcon_pair_start",
             "Generate a one-time pairing code on this device. Another Falcon "
             "device pairs by entering the code (falcon_pair_enter with this "
             "daemon's RPC base URL). The session expires after its TTL. "
             "Returns code, expires_at and ttl_seconds.",
             json::object(), json::array(),
             json{{"title", "Start pairing"},
                  {"readOnlyHint", false},
                  {"openWorldHint", false}}),

        tool("falcon_pair_status",
             "List paired devices and the current pairing session "
             "(pending/confirmed/failed, or null when idle).",
             json::object(), json::array(),
             json{{"title", "Pairing status"},
                  {"readOnlyHint", true},
                  {"openWorldHint", false}}),

        tool("falcon_pair_enter",
             "Pair with a peer device by entering the one-time code shown on "
             "it. endpoint is the peer daemon RPC base URL (e.g. "
             "http://127.0.0.1:6800). Wrong, expired or replayed codes fail "
             "with the peer's reason.",
             [&] {
                 json p = json::object();
                 p["code"] = prop("string",
                                  "Pairing code shown on the peer device "
                                  "(FLCN-XXXXX-XXXXX).");
                 p["endpoint"] = prop("string", "Peer daemon RPC base URL.");
                 return p;
             }(),
             json::array({"code", "endpoint"}),
             json{{"title", "Enter pairing code"},
                  {"readOnlyHint", false},
                  {"openWorldHint", false}}),

        tool("falcon_connection_status",
             "List known devices with connection state (online direct / online "
             "relay / offline) and activity counters. Pass device_id to "
             "filter to a single device.",
             [&] {
                 json p = json::object();
                 p["device_id"] = prop("string", "Optional device id filter.");
                 return p;
             }(),
             json::array(),
             json{{"title", "Connection status"},
                  {"readOnlyHint", true},
                  {"openWorldHint", false}}),

        tool("falcon_connection_probe",
             "Probe one device address: send a UDP echo token to host:port "
             "and wait for the reply. Reports whether the address is "
             "reachable and the round-trip outcome.",
             [&] {
                 json p = json::object();
                 p["device_id"] = prop("string", "Device being probed.");
                 p["host"] = prop("string", "IPv4 host to probe.");
                 json port = prop("integer", "UDP port to probe (1-65535).");
                 port["minimum"] = 1;
                 port["maximum"] = 65535;
                 p["port"] = std::move(port);
                 return p;
             }(),
             json::array({"device_id", "host", "port"}),
             json{{"title", "Probe device"},
                  {"readOnlyHint", true},
                  {"openWorldHint", false}}),

        tool("falcon_transfer_submit",
             "Send a local file to another paired device over the device "
             "transfer channel. Returns a transfer id (xfer-...) for "
             "falcon_transfer_status / falcon_transfer_cancel. Fails when "
             "the transfer transport is not bound (device channel required).",
             [&] {
                 json p = json::object();
                 p["device_id"] = prop("string", "Destination device id.");
                 p["path"] = prop("string", "Local file path to send.");
                 return p;
             }(),
             json::array({"device_id", "path"}),
             json{{"title", "Send file to device"},
                  {"readOnlyHint", false},
                  {"openWorldHint", false}}),

        tool("falcon_transfer_status",
             "List device-to-device transfers (send and receive) with status "
             "and byte counts plus an active/done/failed summary. Pass "
             "transfer_id to fetch one row; an unknown id is an error.",
             [&] {
                 json p = json::object();
                 p["transfer_id"] =
                     prop("string", "Optional transfer id filter.");
                 return p;
             }(),
             json::array(),
             json{{"title", "Transfer status"},
                  {"readOnlyHint", true},
                  {"openWorldHint", false}}),

        tool("falcon_transfer_cancel",
             "Cancel an active (queued or sending) transfer by id. Transfers "
             "already in a terminal state are not cancellable.",
             [&] {
                 json p = json::object();
                 p["transfer_id"] = prop("string", "Transfer id to cancel.");
                 return p;
             }(),
             json::array({"transfer_id"}),
             json{{"title", "Cancel transfer"},
                  {"readOnlyHint", false},
                  {"destructiveHint", true},
                  {"openWorldHint", false}}),

        tool("falcon_search",
             "Search resource sites for downloadable content by keyword. Returns "
             "an array of candidates with title, url (magnet/http/torrent), "
             "size (bytes), type, seeds, peers, source and confidence. Pick a "
             "candidate and pass its url to falcon_add_download to fetch it. "
             "Requires search.enabled=true in the daemon config; otherwise "
             "returns an error and no external request is made.",
             [&] {
                 json p = json::object();
                 p["query"] = prop("string", "Search keyword.");
                 json scopes = json::object();
                 scopes["type"] = "array";
                 scopes["items"] = json{{"type", "string"},
                                        {"enum", json::array({"network", "local", "cloud"})}};
                 scopes["description"] =
                     "Search domains to query (default [\"network\"]). "
                     "network = external resource sites (engines.json); "
                     "local = download task history; cloud = configured cloud "
                     "storages (browse.storages). Each result carries a scope "
                     "field naming its origin.";
                 p["scopes"] = std::move(scopes);
                 json limit = prop("integer", "Maximum results per domain (default 50).");
                 limit["minimum"] = 1;
                 limit["maximum"] = 500;
                 p["limit"] = std::move(limit);
                 json min_seeds = prop("integer", "Minimum seed count filter (default 0).");
                 min_seeds["minimum"] = 0;
                 p["min_seeds"] = std::move(min_seeds);
                 p["category"] = prop("string", "Category filter (site-specific).");
                 json sort_by = json::object();
                 sort_by["type"] = "string";
                 sort_by["enum"] = json::array({"size", "seeds", "date"});
                 sort_by["description"] = "Sort field (default confidence).";
                 p["sort_by"] = std::move(sort_by);
                 p["sort_desc"] = prop("boolean", "Sort descending (default true).");
                 json page = prop("integer", "Result page (default 1).");
                 page["minimum"] = 1;
                 p["page"] = std::move(page);
                 return p;
             }(),
             json::array({"query"}),
             json{{"title", "Search resources"}, {"readOnlyHint", true}, {"openWorldHint", true}}),
    });
}

std::string mcp_server_version() {
    // 构建期注入（daemon CMakeLists，源 = 本包 project(VERSION)）；无注入
    // 即编译错误——版本上报不允许回落到任何硬编码字面量。
    return FALCON_DAEMON_VERSION;
}

} // namespace falcon::daemon::rpc
