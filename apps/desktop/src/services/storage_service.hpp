/**
 * @file storage_service.hpp
 * @brief 云存储服务桥接层 - 连接 Desktop UI 与 libfalcon-storage
 * @author Falcon Team
 * @date 2025-12-21
 */

#pragma once

#include <QObject>
#include <QString>
#include <QMap>
#include <QVariantList>
#include <QVariantMap>
#include <QSharedPointer>
#include <QList>
#include <functional>
#include <QEventLoop>
#include <QTimer>

#include <atomic>
#include <memory>

namespace falcon::desktop {

/**
 * @brief 云存储配置
 */
struct CloudStorageConfig {
    QString name;
    QString protocol;       // s3, oss, cos, kodo, upyun
    QString endpoint;
    QString access_key;
    QString secret_key;
    QString region;
    QString bucket;
    bool is_connected = false;

    bool operator==(const CloudStorageConfig& other) const {
        return name == other.name &&
               protocol == other.protocol &&
               endpoint == other.endpoint &&
               access_key == other.access_key &&
               secret_key == other.secret_key &&
               region == other.region &&
               bucket == other.bucket &&
               is_connected == other.is_connected;
    }
};

/**
 * @brief 远程资源信息
 */
struct RemoteResourceInfo {
    QString name;
    QString path;
    qint64 size = 0;
    QString type;           // file, directory, symlink
    QString modified_time;
    QString mime_type;
    QString etag;
    bool is_hidden = false;
};

/**
 * @brief 存储服务 - 云存储操作接口
 */
class StorageService : public QObject {
    Q_OBJECT

public:
    explicit StorageService(QObject* parent = nullptr);
    ~StorageService() override;

    // 连接管理
    bool connect_storage(const CloudStorageConfig& config);
    void disconnect_storage(const QString& config_name);
    bool is_connected(const QString& config_name) const;
    QStringList connected_storages() const;

    // 配置管理
    void save_config(const CloudStorageConfig& config);
    QList<CloudStorageConfig> load_configs();
    void remove_config(const QString& name);

    // 文件浏览
    using ResourceListCallback = std::function<void(const QList<RemoteResourceInfo>&)>;
    void list_directory(const QString& config_name, const QString& path,
                       ResourceListCallback callback);

    using TreeSearchCallback = std::function<void(
        const QList<RemoteResourceInfo>& results, bool truncated, const QString& error)>;
    std::shared_ptr<std::atomic_bool> search_directory_tree(
        const QString& config_name, const QString& root_path,
        const QString& keyword, TreeSearchCallback callback,
        int max_directories = 4096, int max_depth = 32);

    RemoteResourceInfo get_resource_info(const QString& config_name, const QString& path);

    // 文件操作
    bool create_directory(const QString& config_name, const QString& path);
    bool remove_resource(const QString& config_name, const QString& path, bool recursive = false);
    bool rename_resource(const QString& config_name, const QString& old_path, const QString& new_path);
    bool copy_resource(const QString& config_name, const QString& source_path, const QString& dest_path);

    // 上传文件
    using UploadCallback = std::function<void(bool success, const QString& message)>;
    void upload_file(const QString& config_name, const QString& local_path,
                     const QString& remote_path, UploadCallback callback);
    /// 目标连接的浏览器是否具备上传能力（S3/WebDAV 等已接入写面的协议；
    /// UI 据此预置灰/提示，未连接或能力缺失均 false）
    bool upload_supported(const QString& config_name) const;

    // 配额信息
    QMap<QString, quint64> get_quota_info(const QString& config_name);

    // 下载请求
    void request_download(const QString& config_name, const QString& remote_path,
                         const QString& local_path);

    // 连接测试（NAS 节点页/添加节点对话框，NAS-004/005）
    /**
     * @brief 对配置执行真实连接探活，结果经 connection_tested 异步回传
     *
     * 与 connect_storage 不同：不注册浏览器、不入配置表，纯探测。
     * 协议未被浏览器工厂支持时同步回传 status="failed"。
     * status 取值："connected" / "auth_rejected" / "unreachable" / "failed"。
     */
    void test_connection(const CloudStorageConfig& config);

    /// 协议是否具备真实连接测试能力（BrowserFactory 可创建浏览器）
    bool test_connection_supported(const QString& protocol) const;

signals:
    void connected(const QString& config_name);
    void disconnected(const QString& config_name);
    void error(const QString& config_name, const QString& message);
    void directory_loaded(const QString& config_name, const QString& path, const QList<RemoteResourceInfo>& resources);
    void download_requested(const QString& url, const QString& local_path);
    void connection_tested(const QString& config_name, const QString& status,
                           const QString& message);

private:
    void invalidate_search_index(const QString& config_name);
    struct Impl;
    QSharedPointer<Impl> p_impl_;
};

} // namespace falcon::desktop

/// 信号按值携带配置（NAS 节点页「打开目录」→ 云盘页，todo NAS-008）
Q_DECLARE_METATYPE(falcon::desktop::CloudStorageConfig)
