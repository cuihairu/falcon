/**
 * @file sftp_browser.hpp
 * @brief SFTP 资源浏览器接口（libssh2）
 * @author Falcon Team
 * @date 2026-12-03
 *
 * NAS 场景的 SFTP 存储浏览面（todo NAS-007）：经 libssh2 连接
 * sftp://[user[:pass]@]host[:port]/path，认证序 none → publickey
 * （options.private_key 显式私钥优先）→ password，与 protocols 层
 * SftpHandler 同约定。主机键校验 known_hosts 已知且不匹配 → 硬失败，
 * 未知主机 accept-new（OpenSSH 同语义，新键写回 known_hosts）。
 * 数据面下载由 protocols 层 sftp 插件负责；本类做浏览与轻量
 * 元数据管理（mkdir/unlink/rename），上传面暂未开放。
 */

#pragma once

#include <falcon/storage/resource_browser.hpp>
#include <memory>

namespace falcon {

/**
 * @brief SFTP URL 解析结果
 */
struct SftpUrl {
    std::string host;
    std::uint16_t port = 22;       ///< 空省略 = 22
    std::string username;          ///< URL 内嵌凭据（percent-decode 后）
    std::string password;
    std::string path;              ///< percent-decode 后路径
};

/**
 * @brief SFTP URL 解析器
 */
class SftpUrlParser {
public:
    /**
     * @brief 解析 SFTP URL
     * @param url 形如 sftp://[user[:pass]@]host[:port][/path]
     * @return 解析结果；非法（无 host / 端口越界）时 host 为空。
     *         path 缺省视为 "/"（浏览端点形态；与下载面「无目标必非法」不同）
     */
    static SftpUrl parse(const std::string& url);
};

/**
 * @brief SFTP 浏览器实现类
 */
class SftpBrowser : public IResourceBrowser {
public:
    SftpBrowser();
    ~SftpBrowser() override;

    // IResourceBrowser 接口实现
    std::string get_name() const override;
    ConnectionStatus last_connection_status() const override;
    std::vector<std::string> get_supported_protocols() const override;
    bool can_handle(const std::string& url) const override;
    bool connect(const std::string& url,
                 const std::map<std::string, std::string>& options = {}) override;
    void disconnect() override;
    std::vector<RemoteResource> list_directory(
        const std::string& path,
        const ListOptions& options = {}
    ) override;
    RemoteResource get_resource_info(const std::string& path) override;
    bool create_directory(const std::string& path, bool recursive = false) override;
    bool remove(const std::string& path, bool recursive = false) override;
    bool rename(const std::string& old_path,
                const std::string& new_path) override;
    bool copy(const std::string& source_path,
              const std::string& dest_path) override;
    bool exists(const std::string& path) override;
    bool supports_upload() const override;
    bool upload_file(const std::string& local_path,
                     const std::string& remote_path) override;
    std::string get_current_directory() override;
    bool change_directory(const std::string& path) override;
    std::string get_root_path() override;
    std::map<std::string, uint64_t> get_quota_info() override;

private:
    struct Impl;
    std::unique_ptr<Impl> p_impl_;
};

} // namespace falcon
