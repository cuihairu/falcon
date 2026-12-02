/**
 * @file smb_browser.cpp
 * @brief SMB 资源浏览器实现（libsmb2）
 * @author Falcon Team
 * @date 2026-12-03
 *
 * 连接序：smb2_init_context → 凭据/超时设置（显式凭据时强制
 * NTLMSSP——krb5-enabled 构建下 SPNEGO 否则先试 KRB5 且无票即硬败，
 * 实测 libsmb2 6.x；NTLMSSP 枚举值 1 仅在私有头，公开头未导出）→
 * smb2_connect_share 同步连接共享。失败分类不依赖 errno：认证失败
 * 在 libsmb2 里映射成 -ECONNREFUSED/-111（STATUS_LOGON_FAILURE），
 * 与 TCP 拒连同值——先查 smb2_get_error 内嵌的 NT 状态串再退回
 * errno。套接字/解析由 libsmb2 内部管理（server 串支持 host:port）。
 */

#include <falcon/storage/smb_browser.hpp>
#include <falcon/logger.hpp>

#include <cstddef>
#include <cstdint>
#include <ctime>

#include <smb2/smb2.h>
#include <smb2/libsmb2.h>

#ifdef _WIN32
#include <winsock2.h>
#endif

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace falcon {

namespace {

// smb2_set_authentication() 公开但模式常量在私有头（v6.0.0 enum
// smb2_sec：UNDEFINED=0, NTLMSSP=1, KRB5=2，实测同值）。用自有名字
// 定义，避免与将来公开头可能的同值宏冲突。
#define FALCON_SMB_SEC_NTLMSSP 1

#ifdef _WIN32
struct WsaOnce {
    WsaOnce() {
        WSADATA data{};
        WSAStartup(MAKEWORD(2, 2), &data);
    }
    ~WsaOnce() { WSACleanup(); }
};
WsaOnce& wsa_once() {
    static WsaOnce once;
    return once;
}
#endif

// RFC 3986 percent-decoding（'+' 原样保留，非表单语义；截断/非法转义
// 原样输出）——与 protocols 层同语义
std::string percent_decode(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '%' || i + 2 >= s.size()) {
            out.push_back(s[i]);
            continue;
        }
        const auto hex = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        const int hi = hex(s[i + 1]);
        const int lo = hex(s[i + 2]);
        if (hi < 0 || lo < 0) {
            out.push_back(s[i]);
            continue;
        }
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
    }
    return out;
}

std::string to_lower(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

/// UNIX mtime → "YYYY-MM-DD HH:MM:SS"（本地时区，与 SFTP 浏览器同形态）
std::string format_mtime(std::int64_t mtime) {
    if (mtime <= 0) return {};
    const std::time_t t = static_cast<std::time_t>(mtime);
    std::tm tm_buf{};
#ifdef _WIN32
    if (::localtime_s(&tm_buf, &t) != 0) return {};
#else
    if (::localtime_r(&t, &tm_buf) == nullptr) return {};
#endif
    char buf[32] = {0};
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_buf);
    return std::string(buf);
}

/// 浏览器路径（共享内 POSIX 形态）→ libsmb2 调用串（去首 '/'）。
/// 根 = 空串：libsmb2 内部对 NULL 的归一就是换空串（smb2_opendir
/// 做法），create 编码器按空名打开共享根；其余入口（getinfo 等）
/// 不做 NULL 归一，传 NULL 会 strlen 崩
const char* smb_rel(const std::string& path, std::string& scratch) {
    scratch.clear();
    if (path.empty() || path == "/") {
        return scratch.c_str();  // 空串 = 共享根
    }
    scratch = path.front() == '/' ? path.substr(1) : path;
    return scratch.c_str();
}

/// NT 状态串优先的失败分类（errno 在 libsmb2 里不可靠：认证失败
/// 映射 -111 与 TCP 拒连同值）
struct SmbFailure {
    ConnectionStatus status;
    std::string message;
};

SmbFailure classify_failure(struct smb2_context* ctx, int rc,
                            const std::string& host, std::uint16_t port,
                            const std::string& user, const std::string& share) {
    const std::string detail = smb2_get_error(ctx);
    const std::string lower = to_lower(detail);

    // 认证/授权：LOGON_FAILURE(0xc000006d)、ACCESS_DENIED(0xc0000022)
    if (lower.find("0xc000006d") != std::string::npos ||
        lower.find("logon_failure") != std::string::npos ||
        lower.find("0xc0000022") != std::string::npos ||
        lower.find("access_denied") != std::string::npos) {
        return {ConnectionStatus::AuthRejected,
                "Authentication rejected for user " +
                    (user.empty() ? std::string("(anonymous)") : user)};
    }
    // 共享不存在：BAD_NETWORK_NAME(0xc00000cc)
    if (lower.find("0xc00000cc") != std::string::npos ||
        lower.find("bad_network_name") != std::string::npos) {
        return {ConnectionStatus::Failed,
                "Share \"" + share + "\" not found on " + host};
    }
    // 传输层：TCP 拒连/超时/DNS 解析失败
    if (lower.find("socket connect failed") != std::string::npos ||
        lower.find("can not resolve") != std::string::npos ||
        lower.find("timed out") != std::string::npos ||
        lower.find("timeout") != std::string::npos) {
        return {ConnectionStatus::Unreachable,
                "Cannot reach " + host + ":" + std::to_string(port)};
    }

    // errno 兜底（消息不含已知 NT 串时的保守归类）
    const int err = -rc;
    if (err == EACCES || err == EPERM) {
        return {ConnectionStatus::AuthRejected,
                "Authentication rejected for user " +
                    (user.empty() ? std::string("(anonymous)") : user)};
    }
    if (err == ETIMEDOUT || err == ECONNREFUSED || err == EHOSTUNREACH ||
        err == ENETUNREACH || err == EIO) {
        return {ConnectionStatus::Unreachable,
                "Cannot reach " + host + ":" + std::to_string(port)};
    }
    return {ConnectionStatus::Failed,
            detail.empty() ? "SMB operation failed (rc=" +
                                 std::to_string(rc) + ")"
                           : detail};
}

/// 隐藏文件与通配符过滤（与 WebDavBrowser 同语义）
bool apply_filter(const RemoteResource& res, const ListOptions& options) {
    if (!options.show_hidden && !res.name.empty() && res.name[0] == '.') {
        return false;
    }
    if (options.filter.empty() || options.filter == "*") {
        return true;
    }
    const size_t pos = options.filter.find('*');
    if (pos == std::string::npos) {
        return res.name == options.filter;
    }
    const std::string prefix = options.filter.substr(0, pos);
    const std::string suffix = options.filter.substr(pos + 1);
    if (res.name.size() < prefix.size() + suffix.size()) {
        return false;
    }
    return res.name.compare(0, prefix.size(), prefix) == 0 &&
           res.name.compare(res.name.size() - suffix.size(), suffix.size(),
                            suffix) == 0;
}

void sort_resources(std::vector<RemoteResource>& resources,
                    const ListOptions& options) {
    if (options.sort_by == "name") {
        std::sort(resources.begin(), resources.end(),
            [&](const RemoteResource& a, const RemoteResource& b) {
                return options.sort_desc ? a.name > b.name : a.name < b.name;
            });
    } else if (options.sort_by == "size") {
        std::sort(resources.begin(), resources.end(),
            [&](const RemoteResource& a, const RemoteResource& b) {
                return options.sort_desc ? a.size > b.size : a.size < b.size;
            });
    } else if (options.sort_by == "modified_time") {
        std::sort(resources.begin(), resources.end(),
            [&](const RemoteResource& a, const RemoteResource& b) {
                return options.sort_desc ? a.modified_time > b.modified_time
                                         : a.modified_time < b.modified_time;
            });
    }
}

ResourceType resource_type_from_smb(std::uint32_t smb_type) {
    switch (smb_type) {
        case SMB2_TYPE_FILE:
            return ResourceType::File;
        case SMB2_TYPE_DIRECTORY:
            return ResourceType::Directory;
        case SMB2_TYPE_LINK:
            return ResourceType::Symlink;
        default:
            return ResourceType::Unknown;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// SmbUrlParser
// ---------------------------------------------------------------------------
SmbUrl SmbUrlParser::parse(const std::string& url) {
    SmbUrl out;
    const std::string lower = to_lower(url);
    static const char* kScheme = "smb://";
    if (lower.compare(0, std::strlen(kScheme), kScheme) != 0) {
        return out;  // 非 smb scheme：host 为空表示非法
    }
    std::string rest = url.substr(std::strlen(kScheme));
    if (rest.empty()) return out;

    // userinfo（首个 '/' 之前；percent-decode）。域形态 "domain;user"。
    std::string hostport = rest;
    std::string userpart;
    const auto slash = rest.find('/');
    if (slash != std::string::npos) {
        hostport = rest.substr(0, slash);
        const std::string full_path = rest.substr(slash);
        // 首段 = 共享名；其后 = 共享内路径
        const auto inner = full_path.find('/', 1);
        if (inner == std::string::npos) {
            out.share = percent_decode(full_path.substr(1));
        } else {
            out.share = percent_decode(full_path.substr(1, inner - 1));
            out.path = percent_decode(full_path.substr(inner));  // 含首 '/'
        }
    }
    const auto at = hostport.rfind('@');
    if (at != std::string::npos) {
        userpart = hostport.substr(0, at);
        hostport = hostport.substr(at + 1);
    }
    if (hostport.empty()) return out;

    // [v6]:port / host:port
    std::string host;
    std::string port_str;
    if (!hostport.empty() && hostport[0] == '[') {
        const auto close = hostport.find(']');
        if (close == std::string::npos) return out;
        host = hostport.substr(1, close - 1);
        if (close + 1 < hostport.size() && hostport[close + 1] == ':') {
            port_str = hostport.substr(close + 2);
        }
    } else {
        const auto colon = hostport.rfind(':');
        if (colon != std::string::npos) {
            host = hostport.substr(0, colon);
            port_str = hostport.substr(colon + 1);
        } else {
            host = hostport;
        }
    }
    if (host.empty()) return out;

    if (!port_str.empty()) {
        if (port_str.find_first_not_of("0123456789") != std::string::npos) {
            return out;
        }
        const unsigned long value = std::stoul(port_str);
        if (value == 0 || value > 65535) return out;
        out.port = static_cast<std::uint16_t>(value);
    }
    out.host = host;  // 仅在端口校验通过后落地（非法 URL host 保持空）

    if (!userpart.empty()) {
        // "domain;user[:pass]"（域可省略）
        std::string credpart = userpart;
        const auto semi = userpart.find(';');
        if (semi != std::string::npos) {
            out.domain = percent_decode(userpart.substr(0, semi));
            credpart = userpart.substr(semi + 1);
        }
        const auto colon = credpart.find(':');
        if (colon != std::string::npos) {
            out.username = percent_decode(credpart.substr(0, colon));
            out.password = percent_decode(credpart.substr(colon + 1));
        } else {
            out.username = percent_decode(credpart);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// SmbBrowser::Impl
// ---------------------------------------------------------------------------
struct SmbBrowser::Impl {
    struct smb2_context* ctx = nullptr;

    std::string url_;               // connect() 原始 URL
    std::string host;
    std::uint16_t port = 445;
    std::string share;
    std::string username;
    std::string password;
    std::string domain;
    std::string current_path_ = "/";
    ConnectionStatus last_status = ConnectionStatus::NotConnected;
    std::string last_message;       // 人读失败原因（连接测试回显用）

    void reset_status(ConnectionStatus s, const std::string& message = {}) {
        last_status = s;
        last_message = message;
    }

    void teardown() {
        if (ctx) {
            smb2_disconnect_share(ctx);  // 忽略返回（销毁即收尾）
            smb2_destroy_context(ctx);
            ctx = nullptr;
        }
    }

    /// stat 一条共享内路径（不存在返回 false）
    bool stat_path(const std::string& path, struct smb2_stat_64& st) {
        if (ctx == nullptr) return false;
        std::string scratch;
        return smb2_stat(ctx, smb_rel(path, scratch), &st) == 0;
    }
};

SmbBrowser::SmbBrowser() : p_impl_(std::make_unique<Impl>()) {}
SmbBrowser::~SmbBrowser() = default;

std::string SmbBrowser::get_name() const { return "SMB"; }

ConnectionStatus SmbBrowser::last_connection_status() const {
    return p_impl_->last_status;
}

std::vector<std::string> SmbBrowser::get_supported_protocols() const {
    return {"smb"};
}

bool SmbBrowser::can_handle(const std::string& url) const {
    return to_lower(url).rfind("smb://", 0) == 0;
}

void SmbBrowser::disconnect() {
    p_impl_->teardown();
    p_impl_->reset_status(ConnectionStatus::NotConnected);
}

bool SmbBrowser::connect(const std::string& url,
                         const std::map<std::string, std::string>& options) {
    // 重连语义：先收旧上下文
    p_impl_->teardown();
    p_impl_->reset_status(ConnectionStatus::NotConnected);
#ifdef _WIN32
    wsa_once();
#endif

    const SmbUrl parsed = SmbUrlParser::parse(url);
    if (parsed.host.empty()) {
        FALCON_LOG_ERROR("Invalid SMB URL: {}", url);
        p_impl_->reset_status(ConnectionStatus::Failed, "Invalid SMB URL: " + url);
        return false;
    }
    if (parsed.share.empty()) {
        // SMB 语义：URL 首段路径即共享名，缺省无法定位根（区别于
        // SFTP 缺省 = 根目录）
        p_impl_->reset_status(ConnectionStatus::Failed,
                              "Share not specified in URL (expected "
                              "smb://host/share)");
        return false;
    }
    p_impl_->url_ = url;
    p_impl_->host = parsed.host;
    p_impl_->port = parsed.port;
    p_impl_->share = parsed.share;
    p_impl_->username = parsed.username;
    p_impl_->password = parsed.password;
    p_impl_->domain = parsed.domain;
    p_impl_->current_path_ = parsed.path.empty() ? "/" : parsed.path;

    if (auto it = options.find("username"); it != options.end()) {
        p_impl_->username = it->second;
    }
    if (auto it = options.find("password"); it != options.end()) {
        p_impl_->password = it->second;
    }
    if (auto it = options.find("domain"); it != options.end()) {
        p_impl_->domain = it->second;
    }
    int timeout_seconds = 10;
    if (auto it = options.find("timeout_seconds"); it != options.end()) {
        const int value = std::atoi(it->second.c_str());
        if (value > 0) timeout_seconds = value;
    }

    p_impl_->ctx = smb2_init_context();
    if (p_impl_->ctx == nullptr) {
        p_impl_->reset_status(ConnectionStatus::Failed,
                              "Failed to initialize SMB context");
        return false;
    }
    if (!p_impl_->username.empty()) {
        smb2_set_user(p_impl_->ctx, p_impl_->username.c_str());
    }
    if (!p_impl_->password.empty()) {
        smb2_set_password(p_impl_->ctx, p_impl_->password.c_str());
    }
    if (!p_impl_->domain.empty()) {
        smb2_set_domain(p_impl_->ctx, p_impl_->domain.c_str());
    }
    // 显式凭据 → NTLMSSP（krb5-enabled 构建下 SPNEGO 否则先试 KRB5
    // 且无票即败）；匿名连接保持 UNDEFINED
    if (!p_impl_->username.empty() || !p_impl_->password.empty()) {
        smb2_set_authentication(p_impl_->ctx, FALCON_SMB_SEC_NTLMSSP);
    }
    smb2_set_timeout(p_impl_->ctx, timeout_seconds);

    std::string server = p_impl_->host;
    if (p_impl_->port != 445) {
        server += ":" + std::to_string(p_impl_->port);
    }
    const int rc = smb2_connect_share(p_impl_->ctx, server.c_str(),
                                      p_impl_->share.c_str(), nullptr);
    if (rc != 0) {
        const SmbFailure failure = classify_failure(
            p_impl_->ctx, rc, p_impl_->host, p_impl_->port,
            p_impl_->username, p_impl_->share);
        FALCON_LOG_ERROR("SmbBrowser: connect failed: {}", failure.message);
        p_impl_->teardown();  // 失败上下文不复用（销毁重建）
        p_impl_->reset_status(failure.status, failure.message);
        return false;
    }
    p_impl_->reset_status(ConnectionStatus::Connected);
    return true;
}

std::vector<RemoteResource> SmbBrowser::list_directory(
    const std::string& path, const ListOptions& options) {
    std::vector<RemoteResource> resources;
    if (p_impl_->ctx == nullptr) {
        FALCON_LOG_ERROR("SmbBrowser: not connected");
        return resources;
    }
    const std::string dir = path.empty() ? "/" : path;
    std::string scratch;
    struct smb2dir* handle = smb2_opendir(p_impl_->ctx, smb_rel(dir, scratch));
    if (handle == nullptr) {
        FALCON_LOG_ERROR("SmbBrowser: opendir failed for {}: {}", dir,
                         smb2_get_error(p_impl_->ctx));
        return resources;
    }
    const std::string base = dir.back() == '/' && dir.size() > 1
                                 ? dir.substr(0, dir.size() - 1)
                                 : dir;
    for (;;) {
        struct smb2dirent* ent = smb2_readdir(p_impl_->ctx, handle);
        if (ent == nullptr) break;
        const std::string name(ent->name);
        if (name == "." || name == "..") continue;

        RemoteResource res;
        res.name = name;
        res.path = base == "/" ? "/" + name : base + "/" + name;
        res.type = resource_type_from_smb(ent->st.smb2_type);
        res.size = ent->st.smb2_size;
        // SMB 无 POSIX 权限位/uid-gid：permissions/owner/group 留空
        if (ent->st.smb2_mtime > 0) {
            res.modified_time = format_mtime(
                static_cast<std::int64_t>(ent->st.smb2_mtime));
        }
        if (!apply_filter(res, options)) continue;
        resources.push_back(std::move(res));
    }
    smb2_closedir(p_impl_->ctx, handle);
    sort_resources(resources, options);
    return resources;
}

RemoteResource SmbBrowser::get_resource_info(const std::string& path) {
    RemoteResource res;
    if (p_impl_->ctx == nullptr) return res;
    struct smb2_stat_64 st{};
    if (!p_impl_->stat_path(path, st)) return res;
    res.path = path;
    res.name = path.substr(path.find_last_of('/') + 1);
    res.type = resource_type_from_smb(st.smb2_type);
    res.size = st.smb2_size;
    if (st.smb2_mtime > 0) {
        res.modified_time =
            format_mtime(static_cast<std::int64_t>(st.smb2_mtime));
    }
    return res;
}

bool SmbBrowser::create_directory(const std::string& path, bool recursive) {
    if (p_impl_->ctx == nullptr || path.empty()) return false;
    std::string scratch;
    if (!recursive) {
        return smb2_mkdir(p_impl_->ctx, smb_rel(path, scratch)) == 0;
    }
    // 逐分量创建（已存在的分量不视为失败）
    std::string walked;
    std::istringstream in(path);
    std::string part;
    struct smb2_stat_64 st{};
    while (std::getline(in, part, '/')) {
        if (part.empty()) continue;
        walked += "/" + part;
        if (p_impl_->stat_path(walked, st) &&
            st.smb2_type == SMB2_TYPE_DIRECTORY) {
            continue;
        }
        if (smb2_mkdir(p_impl_->ctx, smb_rel(walked, scratch)) != 0) {
            return false;
        }
    }
    return true;
}

namespace {
// 递归删除目录（自身含在内）；放匿名 ns 复用 Impl 的裸指针
bool remove_tree_recursive(struct smb2_context* ctx,
                           const std::string& path) {
    std::string scratch;
    struct smb2dir* dir = smb2_opendir(ctx, smb_rel(path, scratch));
    if (dir == nullptr) return false;
    std::vector<std::string> children;
    for (;;) {
        struct smb2dirent* ent = smb2_readdir(ctx, dir);
        if (ent == nullptr) break;
        const std::string name(ent->name);
        if (name == "." || name == "..") continue;
        children.push_back(name);
    }
    smb2_closedir(ctx, dir);
    for (const std::string& name : children) {
        const std::string child = path + "/" + name;
        struct smb2_stat_64 st{};
        const bool is_dir = smb2_stat(ctx, smb_rel(child, scratch), &st) == 0 &&
                            st.smb2_type == SMB2_TYPE_DIRECTORY;
        if (is_dir) {
            if (!remove_tree_recursive(ctx, child)) {
                return false;
            }
        } else {
            if (smb2_unlink(ctx, smb_rel(child, scratch)) != 0) {
                return false;
            }
        }
    }
    return smb2_rmdir(ctx, smb_rel(path, scratch)) == 0;
}
} // namespace

bool SmbBrowser::remove(const std::string& path, bool recursive) {
    if (p_impl_->ctx == nullptr || path.empty() || path == "/") return false;
    struct smb2_stat_64 st{};
    if (!p_impl_->stat_path(path, st)) return false;
    if (st.smb2_type != SMB2_TYPE_DIRECTORY) {
        std::string scratch;
        return smb2_unlink(p_impl_->ctx, smb_rel(path, scratch)) == 0;
    }
    if (!recursive) {
        // libsmb2 smb2_rmdir 走 DELETE_ON_CLOSE：samba 对非空目录照删
        //（整树消失，实测）。浏览器契约「非递归不毁子项」必须自证——
        // 删前列目录，非空即拒绝
        std::string scratch;
        struct smb2dir* dir = smb2_opendir(p_impl_->ctx, smb_rel(path, scratch));
        if (dir == nullptr) return false;
        bool has_children = false;
        for (;;) {
            struct smb2dirent* ent = smb2_readdir(p_impl_->ctx, dir);
            if (ent == nullptr) break;
            const std::string name(ent->name);
            if (name == "." || name == "..") continue;
            has_children = true;
            break;
        }
        smb2_closedir(p_impl_->ctx, dir);
        if (has_children) return false;
        return smb2_rmdir(p_impl_->ctx, smb_rel(path, scratch)) == 0;
    }
    // 递归删除保持显式逐项走（不依赖 DELETE_ON_CLOSE 的服务器差异
    // 行为——Windows 服务器对非空目录句柄删除会拒绝）
    return remove_tree_recursive(p_impl_->ctx, path);
}

bool SmbBrowser::rename(const std::string& old_path,
                        const std::string& new_path) {
    if (p_impl_->ctx == nullptr) return false;
    std::string scratch_old;
    std::string scratch_new;
    return smb2_rename(p_impl_->ctx, smb_rel(old_path, scratch_old),
                       smb_rel(new_path, scratch_new)) == 0;
}

bool SmbBrowser::copy(const std::string& /*source_path*/,
                      const std::string& /*dest_path*/) {
    return false;  // SMB 协议无通用服务器端复制原语
}

bool SmbBrowser::exists(const std::string& path) {
    if (p_impl_->ctx == nullptr) return false;
    struct smb2_stat_64 st{};
    return p_impl_->stat_path(path, st);
}

bool SmbBrowser::supports_upload() const { return false; }

bool SmbBrowser::upload_file(const std::string& /*local_path*/,
                             const std::string& /*remote_path*/) {
    return false;  // 上传面暂未开放（数据面走 protocols 层）
}

std::string SmbBrowser::get_current_directory() {
    return p_impl_->current_path_;
}

bool SmbBrowser::change_directory(const std::string& path) {
    if (p_impl_->ctx == nullptr) return false;
    struct smb2_stat_64 st{};
    if (!p_impl_->stat_path(path, st) ||
        st.smb2_type != SMB2_TYPE_DIRECTORY) {
        return false;
    }
    p_impl_->current_path_ = path.empty() ? "/" : path;
    return true;
}

std::string SmbBrowser::get_root_path() { return "/"; }

std::map<std::string, uint64_t> SmbBrowser::get_quota_info() {
    std::map<std::string, uint64_t> quota;
    if (p_impl_->ctx == nullptr) return quota;
    struct smb2_statvfs sv{};
    std::string scratch;
    if (smb2_statvfs(p_impl_->ctx, smb_rel(p_impl_->current_path_, scratch),
                     &sv) != 0) {
        return quota;  // 服务器未实现 → 空 map，与接口约定一致
    }
    const uint64_t frsize = sv.f_frsize ? sv.f_frsize : sv.f_bsize;
    const uint64_t used = (sv.f_blocks > sv.f_bfree)
                              ? (sv.f_blocks - sv.f_bfree) * frsize
                              : 0;
    quota["used"] = used;
    quota["available"] = sv.f_bavail * frsize;
    quota["total"] = sv.f_blocks * frsize;
    return quota;
}

} // namespace falcon
