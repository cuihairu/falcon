/**
 * @file smb_browser.hpp
 * @brief SMB 资源浏览器接口（libsmb2）
 * @author Falcon Team
 * @date 2026-12-03
 *
 * NAS 场景的 SMB 存储浏览面（todo NAS-006）：经 libsmb2 连接
 * smb://[domain;][user[:pass]@]host[:port]/share[/path]。认证走
 * NTLMSSP（显式指定，krb5-enabled 构建下 SPNEGO 否则先试 KRB5 硬败）。
 * 路径语义：URL 首段为共享名（share），浏览器内路径均相对共享根
 * （"/" = 共享根，libsmb2 上下文已锚定共享）。数据面下载由
 * protocols 层负责；本类做浏览与轻量元数据管理（mkdir/unlink/
 * rename），上传面暂未开放。
 */

#pragma once

#include <falcon/storage/resource_browser.hpp>
#include <memory>

namespace falcon {

/**
 * @brief SMB URL 解析结果
 */
struct SmbUrl {
    std::string domain;            ///< "domain;user" 形态的域部分（可空）
    std::string host;
    std::uint16_t port = 445;      ///< 空省略 = 445
    std::string username;          ///< URL 内嵌凭据（percent-decode 后）
    std::string password;
    std::string share;             ///< URL 首段路径 = 共享名（可空 = 未指定）
    std::string path;              ///< 共享名之后的部分（含首 '/'，可空）
};

/**
 * @brief SMB URL 解析器
 */
class SmbUrlParser {
public:
    /**
     * @brief 解析 SMB URL
     * @param url 形如 smb://[domain;][user[:pass]@]host[:port]/share[/path]
     * @return 解析结果；非法（无 host / 端口越界）时 host 为空。
     *         share 缺省为空（连接期报「未指定共享」——SMB 无共享名
     *         不可列目录，与 SFTP 缺省根不同）
     */
    static SmbUrl parse(const std::string& url);
};

/**
 * @brief SMB 浏览器实现类
 */
class SmbBrowser : public IResourceBrowser {
public:
    SmbBrowser();
    ~SmbBrowser() override;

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
