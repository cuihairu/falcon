/**
 * @file sftp_browser.cpp
 * @brief SFTP 资源浏览器实现（libssh2）
 * @author Falcon Team
 * @date 2026-12-03
 *
 * 连接序：非阻塞 TCP 连接（poll 等待，超时可配）→ 恢复阻塞后
 * libssh2 会话握手（libssh2_session_set_timeout 兜握手悬挂）→
 * 主机键校验（known_hosts：已知不匹配硬失败，未知 accept-new 写回）
 * → 认证 none → publickey（显式私钥优先，回落默认键路径）→ password
 * → SFTP 子系统。所有失败经 last_connection_status() 细分回显。
 */

#include <falcon/storage/sftp_browser.hpp>
#include <falcon/logger.hpp>

#include <libssh2.h>
#include <libssh2_sftp.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace falcon {

namespace {

// ---------------------------------------------------------------------------
// 平台套接字初始化（Windows 需 WSAStartup；本类每次进程一份）
// ---------------------------------------------------------------------------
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

void close_socket(int fd) {
#ifdef _WIN32
    ::closesocket(fd);
#else
    ::close(fd);
#endif
}

int last_socket_error() {
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

// ---------------------------------------------------------------------------
// RFC 3986 percent-decoding（'+' 原样保留，非表单语义；截断/非法转义
// 原样输出）——与 protocols 层 SftpHandler 同语义
// ---------------------------------------------------------------------------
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

// known_hosts 条目名：port==22 裸 host，非 22 "[host]:port"（OpenSSH 形态）
std::string known_hosts_name(const std::string& host, std::uint16_t port) {
    if (port == 22) return host;
    return "[" + host + "]:" + std::to_string(port);
}

/// HOME / USERPROFILE 环境变量（平台相关；缺失或为空返回空串）
std::string home_dir() {
#ifdef _WIN32
    const char* home = std::getenv("USERPROFILE");
#else
    const char* home = std::getenv("HOME");
#endif
    return (home && *home) ? std::string(home) : std::string();
}

/// UNIX mtime → "YYYY-MM-DD HH:MM:SS"（本地时区，与 FTP 浏览器同形态）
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

/// libssh2 权限位 → ResourceType
ResourceType resource_type_from_mode(unsigned long perms) {
    if (perms & LIBSSH2_SFTP_S_IFDIR) return ResourceType::Directory;
    if (perms & LIBSSH2_SFTP_S_IFREG) return ResourceType::File;
    if (perms & LIBSSH2_SFTP_S_IFLNK) return ResourceType::Symlink;
    return ResourceType::Unknown;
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

// ---------------------------------------------------------------------------
// 非阻塞 TCP 连接（poll 等待写就绪，超时秒级）；成功返回已连接 fd
//（阻塞模式），失败返回 -1
// ---------------------------------------------------------------------------
int tcp_connect(const std::string& host, std::uint16_t port, int timeout_seconds) {
#ifdef _WIN32
    wsa_once();
#endif
    const int timeout_ms =
        timeout_seconds > 0 ? timeout_seconds * 1000 : 10000;

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints,
                      &result) != 0 || result == nullptr) {
        return -1;
    }

    int fd = -1;
    for (addrinfo* ai = result; ai != nullptr; ai = ai->ai_next) {
        fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            continue;
        }
        // 非阻塞发起，poll 等待连接完成（同步超时上限）
#ifdef _WIN32
        u_long mode = 1;
        ::ioctlsocket(fd, FIONBIO, &mode);
#else
        const int flags = ::fcntl(fd, F_GETFL, 0);
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
#endif
        const int rc = ::connect(fd, ai->ai_addr,
                                 static_cast<socklen_t>(ai->ai_addrlen));
        bool connected = (rc == 0);
        if (!connected) {
            const int err = last_socket_error();
#ifdef _WIN32
            if (err == WSAEWOULDBLOCK || err == WSAEINPROGRESS)
#else
            if (err == EINPROGRESS)
#endif
            {
                pollfd pfd{};
                pfd.fd = fd;
                pfd.events = POLLOUT;
#ifdef _WIN32
                const int pr = ::WSAPoll(&pfd, 1, timeout_ms);
#else
                const int pr = ::poll(&pfd, 1, timeout_ms);
#endif
                if (pr > 0) {
                    int so_error = 0;
                    socklen_t len = sizeof(so_error);
                    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR,
                                     reinterpret_cast<char*>(&so_error),
                                     &len) == 0 && so_error == 0) {
                        connected = true;
                    }
                }
            }
        }
        if (connected) {
            // 恢复阻塞：libssh2 会话后续按阻塞模式走
#ifdef _WIN32
            u_long off = 0;
            ::ioctlsocket(fd, FIONBIO, &off);
#else
            const int flags = ::fcntl(fd, F_GETFL, 0);
            ::fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
#endif
            break;
        }
        close_socket(fd);
        fd = -1;
    }
    ::freeaddrinfo(result);
    return fd;
}

} // namespace

// ---------------------------------------------------------------------------
// SftpUrlParser
// ---------------------------------------------------------------------------
SftpUrl SftpUrlParser::parse(const std::string& url) {
    SftpUrl out;
    const std::string lower = to_lower(url);
    static const char* kScheme = "sftp://";
    if (lower.compare(0, std::strlen(kScheme), kScheme) != 0) {
        return out;  // 非 sftp scheme：host 为空表示非法
    }
    std::string rest = url.substr(std::strlen(kScheme));
    if (rest.empty()) return out;

    // userinfo（首个 '/' 之前；percent-decode）。浏览端点可无 path
    //（= 根目录，与下载面不同——下载面无目标文件必非法）
    std::string hostport = rest;
    std::string userpart;
    const auto slash = rest.find('/');
    if (slash != std::string::npos) {
        hostport = rest.substr(0, slash);
        out.path = percent_decode(rest.substr(slash));  // 含首 '/'
    } else {
        out.path = "/";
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
        const auto colon = userpart.find(':');
        if (colon != std::string::npos) {
            out.username = percent_decode(userpart.substr(0, colon));
            out.password = percent_decode(userpart.substr(colon + 1));
        } else {
            out.username = percent_decode(userpart);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// SftpBrowser::Impl
// ---------------------------------------------------------------------------
struct SftpBrowser::Impl {
    int socket_fd = -1;
    LIBSSH2_SESSION* session = nullptr;
    LIBSSH2_SFTP* sftp = nullptr;

    std::string url_;               // connect() 原始 URL
    std::string host;
    std::uint16_t port = 22;
    std::string username;
    std::string password;
    std::string private_key;        // options.private_key 显式私钥路径
    std::string current_path_ = "/";
    ConnectionStatus last_status = ConnectionStatus::NotConnected;
    std::string last_message;       // 人读失败原因（连接测试回显用）

    void reset_status(ConnectionStatus s, const std::string& message = {}) {
        last_status = s;
        last_message = message;
    }

    void teardown() {
        if (sftp) {
            libssh2_sftp_shutdown(sftp);
            sftp = nullptr;
        }
        if (session) {
            libssh2_session_disconnect(session, "Normal shutdown");
            libssh2_session_free(session);
            session = nullptr;
        }
        if (socket_fd >= 0) {
            close_socket(socket_fd);
            socket_fd = -1;
        }
    }

    /// stat 一条路径（不存在返回 false）
    bool stat_path(const std::string& path, LIBSSH2_SFTP_ATTRIBUTES& attrs) {
        if (!sftp) return false;
        return libssh2_sftp_stat(sftp, path.c_str(), &attrs) == 0;
    }

    /// 主机键校验：已知且匹配 → ok；已知不匹配 → 硬失败；未知 →
    /// accept-new（OpenSSH 同语义：接受并写回 known_hosts）
    bool verify_host_key() {
        size_t key_len = 0;
        int key_type_raw = 0;
        const char* key = libssh2_session_hostkey(session, &key_len,
                                                  &key_type_raw);
        if (key == nullptr) {
            reset_status(ConnectionStatus::Failed, "Failed to read host key");
            return false;
        }

        int known_key_type = 0;
        switch (key_type_raw) {
            case LIBSSH2_HOSTKEY_TYPE_RSA:
                known_key_type = LIBSSH2_KNOWNHOST_KEY_SSHRSA;
                break;
            case LIBSSH2_HOSTKEY_TYPE_ECDSA_256:
                known_key_type = LIBSSH2_KNOWNHOST_KEY_ECDSA_256;
                break;
            case LIBSSH2_HOSTKEY_TYPE_ECDSA_384:
                known_key_type = LIBSSH2_KNOWNHOST_KEY_ECDSA_384;
                break;
            case LIBSSH2_HOSTKEY_TYPE_ECDSA_521:
                known_key_type = LIBSSH2_KNOWNHOST_KEY_ECDSA_521;
                break;
            case LIBSSH2_HOSTKEY_TYPE_ED25519:
                known_key_type = LIBSSH2_KNOWNHOST_KEY_ED25519;
                break;
            default:
                known_key_type = LIBSSH2_KNOWNHOST_KEY_UNKNOWN;
                break;
        }
        const int typemask = LIBSSH2_KNOWNHOST_TYPE_PLAIN |
                             LIBSSH2_KNOWNHOST_KEYENC_RAW |
                             known_key_type;

        const std::string home = home_dir();
        const std::string known_hosts_path =
            home.empty() ? std::string() : (std::filesystem::path(home) / ".ssh" / "known_hosts").generic_string();

        LIBSSH2_KNOWNHOSTS* known = libssh2_knownhost_init(session);
        bool mismatch = false;
        bool known_entry = false;
        if (known != nullptr && !known_hosts_path.empty()) {
            if (libssh2_knownhost_readfile(known, known_hosts_path.c_str(),
                                           LIBSSH2_KNOWNHOST_FILE_OPENSSH) > 0) {
                libssh2_knownhost* entry = nullptr;
                const std::string name = known_hosts_name(host, port);
                const int check = libssh2_knownhost_check(
                    known, name.c_str(), key, key_len, typemask, &entry);
                if (check == LIBSSH2_KNOWNHOST_CHECK_MATCH) {
                    known_entry = true;
                } else if (check == LIBSSH2_KNOWNHOST_CHECK_MISMATCH) {
                    mismatch = true;
                }
                // LIBSSH2_KNOWNHOST_CHECK_FAILURE / NOTFOUND → 未知主机
            }
        }

        if (mismatch) {
            if (known != nullptr) libssh2_knownhost_free(known);
            reset_status(ConnectionStatus::Failed,
                         "Host key mismatch for " + host +
                         " (possible MITM); refusing to connect");
            return false;
        }

        if (!known_entry && known != nullptr && !known_hosts_path.empty()) {
            // accept-new：登记新键并写回 known_hosts（写失败仅告警）
            const std::string name = known_hosts_name(host, port);
            libssh2_knownhost* stored = nullptr;
            if (libssh2_knownhost_addc(known, name.c_str(), nullptr, key,
                                       key_len, nullptr, 0, typemask,
                                       &stored) == 0) {
                if (libssh2_knownhost_writefile(known, known_hosts_path.c_str(),
                                                LIBSSH2_KNOWNHOST_FILE_OPENSSH) != 0) {
                    FALCON_LOG_WARN("SftpBrowser: could not persist new host key to {}",
                                    known_hosts_path);
                }
            }
        }
        if (known != nullptr) libssh2_knownhost_free(known);
        return true;
    }

    /// 认证 none → publickey（显式 → 默认路径）→ password
    bool authenticate() {
        const std::string user = username;
        // userauth_list 以 "none" 认证请求换取方法列表；服务器若接受
        // none，会话在此即已认证
        char* methods_c = libssh2_userauth_list(session, user.c_str(),
                                                static_cast<unsigned>(user.size()));
        std::string methods = methods_c ? methods_c : "";
        if (libssh2_userauth_authenticated(session) == 1) {
            return true;
        }

        // publickey：显式私钥优先，回落 ~/.ssh/id_ed25519 → id_rsa
        const std::string home = home_dir();
        std::vector<std::string> key_candidates;
        if (!private_key.empty()) {
            key_candidates.push_back(private_key);
        } else if (!home.empty()) {
            key_candidates.push_back(
                (std::filesystem::path(home) / ".ssh" / "id_ed25519").generic_string());
            key_candidates.push_back(
                (std::filesystem::path(home) / ".ssh" / "id_rsa").generic_string());
        }
        for (const std::string& key_path : key_candidates) {
            std::error_code ec;
            if (!std::filesystem::exists(key_path, ec) && private_key.empty()) {
                continue;  // 默认候选不存在直接跳过；显式私钥仍要试（报真错误）
            }
            if (libssh2_userauth_publickey_fromfile(
                    session, user.c_str(), nullptr, key_path.c_str(),
                    nullptr) == 0) {
                return true;
            }
            if (!private_key.empty()) {
                reset_status(ConnectionStatus::AuthRejected,
                             "Public key authentication rejected");
                return false;
            }
        }

        // password（服务器未开放 password 认证或凭据错误均到此）
        const bool password_supported =
            methods.empty() || methods.find("password") != std::string::npos;
        if (password_supported) {
            if (libssh2_userauth_password(session, user.c_str(),
                                          password.c_str()) == 0) {
                return true;
            }
        }
        reset_status(ConnectionStatus::AuthRejected,
                     "Authentication rejected for user " + user);
        return false;
    }

    /// 递归删除目录（自身含在内）
    bool remove_tree(const std::string& path) {
        LIBSSH2_SFTP_HANDLE* dir = libssh2_sftp_opendir(sftp, path.c_str());
        if (dir == nullptr) return false;
        std::vector<std::string> children;
        for (;;) {
            char name_buf[512];
            LIBSSH2_SFTP_ATTRIBUTES attrs{};
            const int rc = libssh2_sftp_readdir_ex(
                dir, name_buf, sizeof(name_buf), nullptr, 0, &attrs);
            if (rc <= 0) break;
            const std::string name(name_buf, static_cast<std::size_t>(rc));
            if (name == "." || name == "..") continue;
            const std::string child = path + "/" + name;
            const bool is_dir = (attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) &&
                                (attrs.permissions & LIBSSH2_SFTP_S_IFDIR);
            if (is_dir) {
                if (!remove_tree(child)) {
                    libssh2_sftp_closedir(dir);
                    return false;
                }
            } else {
                if (libssh2_sftp_unlink(sftp, child.c_str()) != 0) {
                    libssh2_sftp_closedir(dir);
                    return false;
                }
            }
        }
        libssh2_sftp_closedir(dir);
        return libssh2_sftp_rmdir(sftp, path.c_str()) == 0;
    }
};

SftpBrowser::SftpBrowser() : p_impl_(std::make_unique<Impl>()) {}
SftpBrowser::~SftpBrowser() = default;

std::string SftpBrowser::get_name() const { return "SFTP"; }

ConnectionStatus SftpBrowser::last_connection_status() const {
    return p_impl_->last_status;
}

std::vector<std::string> SftpBrowser::get_supported_protocols() const {
    return {"sftp"};
}

bool SftpBrowser::can_handle(const std::string& url) const {
    return to_lower(url).rfind("sftp://", 0) == 0;
}

void SftpBrowser::disconnect() {
    p_impl_->teardown();
    p_impl_->reset_status(ConnectionStatus::NotConnected);
}

bool SftpBrowser::connect(const std::string& url,
                          const std::map<std::string, std::string>& options) {
    // 重连语义：先收旧会话
    p_impl_->teardown();
    p_impl_->reset_status(ConnectionStatus::NotConnected);

    const SftpUrl parsed = SftpUrlParser::parse(url);
    if (parsed.host.empty()) {
        FALCON_LOG_ERROR("Invalid SFTP URL: {}", url);
        p_impl_->reset_status(ConnectionStatus::Failed, "Invalid SFTP URL: " + url);
        return false;
    }
    p_impl_->url_ = url;
    p_impl_->host = parsed.host;
    p_impl_->port = parsed.port;
    p_impl_->username = parsed.username;
    p_impl_->password = parsed.password;
    p_impl_->current_path_ = parsed.path.empty() ? "/" : parsed.path;

    if (auto it = options.find("username"); it != options.end()) {
        p_impl_->username = it->second;
    }
    if (auto it = options.find("password"); it != options.end()) {
        p_impl_->password = it->second;
    }
    if (auto it = options.find("private_key"); it != options.end()) {
        p_impl_->private_key = it->second;
    }
    int timeout_seconds = 10;
    if (auto it = options.find("timeout_seconds"); it != options.end()) {
        const int value = std::atoi(it->second.c_str());
        if (value > 0) timeout_seconds = value;
    }

    p_impl_->socket_fd = tcp_connect(parsed.host, parsed.port, timeout_seconds);
    if (p_impl_->socket_fd < 0) {
        p_impl_->reset_status(ConnectionStatus::Unreachable,
                              "Cannot reach " + parsed.host + ":" +
                              std::to_string(parsed.port));
        return false;
    }

    p_impl_->session = libssh2_session_init();
    if (p_impl_->session == nullptr) {
        p_impl_->teardown();
        p_impl_->reset_status(ConnectionStatus::Failed,
                              "Failed to initialize SSH session");
        return false;
    }
    libssh2_session_set_blocking(p_impl_->session, 1);
    libssh2_session_set_timeout(p_impl_->session,
                                static_cast<long>(timeout_seconds) * 1000L);
    if (libssh2_session_handshake(p_impl_->session, p_impl_->socket_fd) != 0) {
        p_impl_->teardown();
        p_impl_->reset_status(ConnectionStatus::Unreachable,
                              "SSH handshake failed with " + parsed.host);
        return false;
    }
    if (!p_impl_->verify_host_key()) {
        p_impl_->teardown();  // 保留 last_status（teardown 不动状态）
        return false;
    }
    if (p_impl_->username.empty()) {
        p_impl_->teardown();
        p_impl_->reset_status(ConnectionStatus::AuthRejected,
                              "No username provided");
        return false;
    }
    if (!p_impl_->authenticate()) {
        p_impl_->teardown();
        return false;
    }

    p_impl_->sftp = libssh2_sftp_init(p_impl_->session);
    if (p_impl_->sftp == nullptr) {
        p_impl_->teardown();
        p_impl_->reset_status(ConnectionStatus::Failed,
                              "Failed to start SFTP subsystem");
        return false;
    }
    p_impl_->reset_status(ConnectionStatus::Connected);
    return true;
}

std::vector<RemoteResource> SftpBrowser::list_directory(
    const std::string& path, const ListOptions& options) {
    std::vector<RemoteResource> resources;
    if (p_impl_->sftp == nullptr) {
        FALCON_LOG_ERROR("SftpBrowser: not connected");
        return resources;
    }
    const std::string dir = path.empty() ? "/" : path;
    LIBSSH2_SFTP_HANDLE* handle =
        libssh2_sftp_opendir(p_impl_->sftp, dir.c_str());
    if (handle == nullptr) {
        FALCON_LOG_ERROR("SftpBrowser: opendir failed for {}", dir);
        return resources;
    }
    const std::string base = dir.back() == '/' && dir.size() > 1
                                 ? dir.substr(0, dir.size() - 1)
                                 : dir;
    for (;;) {
        char name_buf[1024];
        LIBSSH2_SFTP_ATTRIBUTES attrs{};
        const int rc = libssh2_sftp_readdir_ex(handle, name_buf,
                                               sizeof(name_buf), nullptr, 0,
                                               &attrs);
        if (rc <= 0) break;
        const std::string name(name_buf, static_cast<std::size_t>(rc));
        if (name == "." || name == "..") continue;

        RemoteResource res;
        res.name = name;
        res.path = base == "/" ? "/" + name : base + "/" + name;
        if (attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) {
            res.type = resource_type_from_mode(attrs.permissions);
            res.permissions = FilePermissions::from_octal(
                static_cast<int>(attrs.permissions & 0777));
        }
        if (attrs.flags & LIBSSH2_SFTP_ATTR_SIZE) {
            res.size = attrs.filesize;
        }
        if (attrs.flags & LIBSSH2_SFTP_ATTR_ACMODTIME) {
            res.modified_time = format_mtime(
                static_cast<std::int64_t>(attrs.mtime));
        }
        if (attrs.flags & LIBSSH2_SFTP_ATTR_UIDGID) {
            res.owner = std::to_string(attrs.uid);
            res.group = std::to_string(attrs.gid);
        }
        if (!apply_filter(res, options)) continue;
        resources.push_back(std::move(res));
    }
    libssh2_sftp_closedir(handle);
    sort_resources(resources, options);
    return resources;
}

RemoteResource SftpBrowser::get_resource_info(const std::string& path) {
    RemoteResource res;
    if (p_impl_->sftp == nullptr) return res;
    LIBSSH2_SFTP_ATTRIBUTES attrs{};
    if (!p_impl_->stat_path(path, attrs)) return res;
    res.path = path;
    res.name = path.substr(path.find_last_of('/') + 1);
    if (attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) {
        res.type = resource_type_from_mode(attrs.permissions);
        res.permissions = FilePermissions::from_octal(
            static_cast<int>(attrs.permissions & 0777));
    }
    if (attrs.flags & LIBSSH2_SFTP_ATTR_SIZE) res.size = attrs.filesize;
    if (attrs.flags & LIBSSH2_SFTP_ATTR_ACMODTIME) {
        res.modified_time = format_mtime(static_cast<std::int64_t>(attrs.mtime));
    }
    if (attrs.flags & LIBSSH2_SFTP_ATTR_UIDGID) {
        res.owner = std::to_string(attrs.uid);
        res.group = std::to_string(attrs.gid);
    }
    return res;
}

bool SftpBrowser::create_directory(const std::string& path, bool recursive) {
    if (p_impl_->sftp == nullptr || path.empty()) return false;
    if (!recursive) {
        return libssh2_sftp_mkdir(p_impl_->sftp, path.c_str(),
                                  LIBSSH2_SFTP_S_IRWXU |
                                  LIBSSH2_SFTP_S_IRWXG |
                                  LIBSSH2_SFTP_S_IROTH | LIBSSH2_SFTP_S_IXOTH) == 0;
    }
    // 逐分量创建（已存在的分量不视为失败）
    std::string walked;
    std::istringstream in(path);
    std::string part;
    while (std::getline(in, part, '/')) {
        if (part.empty()) continue;
        walked += "/" + part;
        LIBSSH2_SFTP_ATTRIBUTES attrs{};
        if (p_impl_->stat_path(walked, attrs) &&
            (attrs.permissions & LIBSSH2_SFTP_S_IFDIR)) {
            continue;
        }
        if (libssh2_sftp_mkdir(p_impl_->sftp, walked.c_str(),
                               LIBSSH2_SFTP_S_IRWXU |
                               LIBSSH2_SFTP_S_IRWXG |
                               LIBSSH2_SFTP_S_IROTH | LIBSSH2_SFTP_S_IXOTH) != 0) {
            return false;
        }
    }
    return true;
}

bool SftpBrowser::remove(const std::string& path, bool recursive) {
    if (p_impl_->sftp == nullptr || path.empty() || path == "/") return false;
    LIBSSH2_SFTP_ATTRIBUTES attrs{};
    if (!p_impl_->stat_path(path, attrs)) return false;
    const bool is_dir = (attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) &&
                        (attrs.permissions & LIBSSH2_SFTP_S_IFDIR);
    if (!is_dir) {
        return libssh2_sftp_unlink(p_impl_->sftp, path.c_str()) == 0;
    }
    if (!recursive) {
        return libssh2_sftp_rmdir(p_impl_->sftp, path.c_str()) == 0;
    }
    return p_impl_->remove_tree(path);
}

bool SftpBrowser::rename(const std::string& old_path,
                         const std::string& new_path) {
    if (p_impl_->sftp == nullptr) return false;
    return libssh2_sftp_rename_ex(
               p_impl_->sftp, old_path.c_str(),
               static_cast<unsigned>(old_path.size()), new_path.c_str(),
               static_cast<unsigned>(new_path.size()),
               LIBSSH2_SFTP_RENAME_OVERWRITE | LIBSSH2_SFTP_RENAME_ATOMIC |
                   LIBSSH2_SFTP_RENAME_NATIVE) == 0;
}

bool SftpBrowser::copy(const std::string& /*source_path*/,
                       const std::string& /*dest_path*/) {
    return false;  // SFTP 协议无服务器端复制原语
}

bool SftpBrowser::exists(const std::string& path) {
    if (p_impl_->sftp == nullptr) return false;
    LIBSSH2_SFTP_ATTRIBUTES attrs{};
    return p_impl_->stat_path(path, attrs);
}

bool SftpBrowser::supports_upload() const { return false; }

bool SftpBrowser::upload_file(const std::string& /*local_path*/,
                              const std::string& /*remote_path*/) {
    return false;  // 上传面暂未开放（数据面走 protocols 层 sftp 插件）
}

std::string SftpBrowser::get_current_directory() {
    return p_impl_->current_path_;
}

bool SftpBrowser::change_directory(const std::string& path) {
    if (p_impl_->sftp == nullptr) return false;
    LIBSSH2_SFTP_ATTRIBUTES attrs{};
    if (!p_impl_->stat_path(path, attrs) ||
        !(attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) ||
        !(attrs.permissions & LIBSSH2_SFTP_S_IFDIR)) {
        return false;
    }
    p_impl_->current_path_ = path;
    return true;
}

std::string SftpBrowser::get_root_path() { return "/"; }

std::map<std::string, uint64_t> SftpBrowser::get_quota_info() {
    return {};  // SFTP 无配额原语
}

} // namespace falcon
