/**
 * @file storage_service.cpp
 * @brief 云存储服务桥接层实现 - 连接 Desktop UI 与 libfalcon-storage
 * @author Falcon Team
 * @date 2025-12-21
 */

#include "storage_service.hpp"
#include <QSettings>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonDocument>
#include <QThread>
#include <QMutexLocker>
#include <QMutex>
#include <QFuture>
#include <QElapsedTimer>
#include <QDir>
#include <QDateTime>
#include <QSet>
#include <QtConcurrent>
#include <deque>
#include <functional>

#include <falcon/storage/resource_browser.hpp>

namespace falcon::desktop {

// ============================================================================
// 类型转换辅助函数
// ============================================================================

namespace {

/**
 * @brief 将 libfalcon::RemoteResource 转换为 Qt::RemoteResourceInfo
 */
RemoteResourceInfo to_qt_resource_info(const falcon::RemoteResource& resource) {
    RemoteResourceInfo info;

    info.name = QString::fromStdString(resource.name);
    info.path = QString::fromStdString(resource.path);
    info.size = static_cast<qint64>(resource.size);

    // 转换资源类型
    switch (resource.type) {
        case falcon::ResourceType::File:
            info.type = "file";
            break;
        case falcon::ResourceType::Directory:
            info.type = "directory";
            break;
        case falcon::ResourceType::Symlink:
            info.type = "symlink";
            break;
        default:
            info.type = "unknown";
            break;
    }

    info.modified_time = QString::fromStdString(resource.modified_time);
    info.mime_type = QString::fromStdString(resource.mime_type);
    info.etag = QString::fromStdString(resource.etag);
    info.is_hidden = !resource.name.empty() && resource.name[0] == '.';

    return info;
}

/**
 * @brief 判断是否为 WebDAV 族协议（WebDavBrowser 承接的网盘/端点）
 */
bool is_webdav_protocol(const QString& protocol) {
    return protocol == "webdav" || protocol == "dav" ||
           protocol == "davs" || protocol == "webdavs";
}

/**
 * @brief 将 Qt::CloudStorageConfig 转换为 libfalcon 连接选项
 */
std::map<std::string, std::string> to_connection_options(const CloudStorageConfig& config) {
    std::map<std::string, std::string> options;

    if (is_webdav_protocol(config.protocol)) {
        // WebDAV/网盘：Access Key 字段复用为用户名，Secret Key 为密码
        options["username"] = config.access_key.toStdString();
        options["password"] = config.secret_key.toStdString();
        return options;
    }

    if (config.protocol.compare(QStringLiteral("sftp"), Qt::CaseInsensitive) == 0) {
        // SFTP：Access Key 字段复用为用户名，Secret Key 为密码（可空走
        // 本机默认密钥回落）；本机私钥路径暂无节点字段，走浏览器默认探测
        options["username"] = config.access_key.toStdString();
        options["password"] = config.secret_key.toStdString();
        return options;
    }

    if (config.protocol.compare(QStringLiteral("smb"), Qt::CaseInsensitive) == 0) {
        // SMB：Access Key 字段复用为用户名，Secret Key 为密码，Region
        // 字段复用为域（domain;user 形态的域部分，可空）
        options["username"] = config.access_key.toStdString();
        options["password"] = config.secret_key.toStdString();
        options["domain"] = config.region.toStdString();
        return options;
    }

    options["access_key_id"] = config.access_key.toStdString();
    options["secret_access_key"] = config.secret_key.toStdString();
    options["region"] = config.region.toStdString();
    options["bucket"] = config.bucket.toStdString();

    if (!config.endpoint.isEmpty()) {
        options["endpoint"] = config.endpoint.toStdString();
    }

    return options;
}

} // anonymous namespace

// ============================================================================
// StorageService::Impl
// ============================================================================

struct StorageService::Impl {
    struct SearchIndexSnapshot {
        QList<RemoteResourceInfo> entries;
        QString root_path;
        int max_directories = 0;
        int max_depth = 0;
        bool truncated = false;
        QString error;
        qint64 created_at_ms = 0;
    };

    // 配置和连接状态
    QMap<QString, CloudStorageConfig> configs;
    std::map<QString, std::shared_ptr<falcon::IResourceBrowser>> browsers;
    QMap<QString, bool> connected;
    QMutex mutex;
    // 浏览器操作串行化：一个浏览器实例持一个 curl 句柄，两个 worker
    // 并发跑同一句柄是未定义行为（连接成功后 list_directory 与挂起上传
    // 同帧发车即触发 CURLE_FAILED_INIT/段错误——UI-CLOUD-004 实证）。
    // 锁序恒 browser_mutex → mutex，无反序
    QMutex browser_mutex;

    // 当前路径缓存
    QMap<QString, QString> current_paths;
    QMap<QString, SearchIndexSnapshot> search_indices;
    QMap<QString, quint64> search_index_generations;

    /**
     * @brief 获取或创建指定配置的浏览器
     */
    std::shared_ptr<falcon::IResourceBrowser> get_browser(const QString& config_name) {
        QMutexLocker locker(&mutex);

        auto it = browsers.find(config_name);
        if (it == browsers.end()) {
            return {};
        }

        return it->second;
    }

    /**
     * @brief 生成连接 URL
     */
    std::string build_connection_url(const CloudStorageConfig& config) {
        std::string proto = config.protocol.toStdString();

        if (proto == "s3") {
            return "s3://" + config.bucket.toStdString();
        } else if (proto == "oss") {
            return "oss://" + config.bucket.toStdString();
        } else if (proto == "cos") {
            return "cos://" + config.bucket.toStdString();
        } else if (proto == "kodo" || proto == "qiniu") {
            return "kodo://" + config.bucket.toStdString();
        } else if (proto == "upyun") {
            return "upyun://" + config.bucket.toStdString();
        }

        // SFTP：endpoint 即完整 URL（sftp://[user[:pass]@]host[:port]/base；
        // 裸 host:port 形态补 sftp:// 前缀），供 SftpUrlParser 解析
        if (proto == "sftp") {
            std::string ep = config.endpoint.toStdString();
            if (ep.empty()) {
                return "";
            }
            if (ep.rfind("sftp://", 0) == 0) {
                return ep;
            }
            return "sftp://" + ep;
        }

        // SMB：endpoint 即完整 URL（smb://[domain;][user[:pass]@]
        // host[:port]/share[/path]；裸 host[:port][/share] 形态补 smb://
        // 前缀），供 SmbUrlParser 解析
        if (proto == "smb") {
            std::string ep = config.endpoint.toStdString();
            if (ep.empty()) {
                return "";
            }
            if (ep.rfind("smb://", 0) == 0) {
                return ep;
            }
            return "smb://" + ep;
        }

        // WebDAV 族：endpoint 即完整端点（预设模板/http(s):// 均可），
        // 统一改写为 dav/davs scheme 供 WebDavUrlParser 解析
        if (is_webdav_protocol(config.protocol)) {
            std::string ep = config.endpoint.toStdString();
            if (ep.empty()) {
                return "";
            }
            if (ep.rfind("webdavs://", 0) == 0 || ep.rfind("davs://", 0) == 0 ||
                ep.rfind("webdav://", 0) == 0 || ep.rfind("dav://", 0) == 0) {
                return ep;
            }
            if (ep.rfind("https://", 0) == 0) {
                return "davs://" + ep.substr(8);
            }
            if (ep.rfind("http://", 0) == 0) {
                return "dav://" + ep.substr(7);
            }
            return "dav://" + ep;
        }

        return "";
    }
};

// ============================================================================
// StorageService 实现
// ============================================================================

StorageService::StorageService(QObject* parent)
    : QObject(parent)
    , p_impl_(QSharedPointer<Impl>::create()) {

    // 加载已保存的配置
    auto configs = load_configs();
    for (const auto& config : configs) {
        p_impl_->configs[config.name] = config;
        p_impl_->connected[config.name] = false;
    }
}

StorageService::~StorageService() = default;

bool StorageService::connect_storage(const CloudStorageConfig& config) {
    {
        QMutexLocker locker(&p_impl_->mutex);
        p_impl_->configs[config.name] = config;
    }

    // 创建浏览器实例
    auto browser = falcon::BrowserFactory::create_browser(config.protocol.toStdString());
    if (!browser) {
        emit error(config.name,
            tr("Unsupported protocol: %1").arg(config.protocol));
        return false;
    }
    auto shared_browser = std::shared_ptr<falcon::IResourceBrowser>(std::move(browser));

    // 构建连接 URL
    std::string url = p_impl_->build_connection_url(config);
    if (url.empty()) {
        emit error(config.name,
            tr("Failed to build connection URL"));
        return false;
    }

    // 转换连接选项
    auto options = to_connection_options(config);

    // 尝试连接（在后台线程执行）
    bool success = false;
    QString error_message;

    QEventLoop loop;
    QElapsedTimer timer;
    timer.start();
    QFuture<bool> future = QtConcurrent::run([shared_browser, url, options, &error_message]() {
        try {
            return shared_browser->connect(url, options);
        } catch (const std::exception& e) {
            error_message = QString::fromStdString(e.what());
            return false;
        }
    });

    // 等待连接完成（最多 30 秒）
    while (!future.isFinished() && timer.elapsed() < 30000) {
        loop.processEvents(QEventLoop::AllEvents, 50);
    }

    if (future.isFinished()) {
        success = future.result();
    }

    if (!success) {
        if (error_message.isEmpty()) {
            error_message = tr("Connection timeout or failed");
        }
        emit error(config.name, error_message);
        return false;
    }

    // 保存浏览器实例
    {
        QMutexLocker locker(&p_impl_->mutex);
        p_impl_->browsers[config.name] = std::move(shared_browser);
        p_impl_->connected[config.name] = true;
        p_impl_->current_paths[config.name] = "/";
        p_impl_->search_indices.remove(config.name);
        ++p_impl_->search_index_generations[config.name];
    }

    emit connected(config.name);
    return true;
}

void StorageService::test_connection(const CloudStorageConfig& config) {
    // 纯探测：独立浏览器实例（不注册、不入配置表），探活自带超时防吊死
    auto browser = falcon::BrowserFactory::create_browser(config.protocol.toStdString());
    if (!browser) {
        emit connection_tested(config.name, QStringLiteral("failed"),
            tr("Unsupported protocol: %1").arg(config.protocol));
        return;
    }
    auto shared_browser = std::shared_ptr<falcon::IResourceBrowser>(std::move(browser));

    std::string url = p_impl_->build_connection_url(config);
    if (url.empty()) {
        emit connection_tested(config.name, QStringLiteral("failed"),
            tr("Failed to build connection URL"));
        return;
    }

    if (config.protocol.compare(QStringLiteral("s3"), Qt::CaseInsensitive) == 0
        && config.bucket.trimmed().isEmpty()) {
        emit connection_tested(config.name, QStringLiteral("failed"),
            tr("S3 test requires a bucket (fill the Region field as \"Region, Bucket\")"));
        return;
    }

    auto options = to_connection_options(config);
    options["timeout_seconds"] = "10";

    QEventLoop loop;
    QElapsedTimer timer;
    timer.start();
    QString error_message;
    QFuture<bool> future = QtConcurrent::run([shared_browser, url, options,
                                              &error_message]() {
        try {
            return shared_browser->connect(url, options);
        } catch (const std::exception& e) {
            error_message = QString::fromStdString(e.what());
            return false;
        }
    });

    // 探活请求带 10s 超时，此上限仅为兜底
    while (!future.isFinished() && timer.elapsed() < 30000) {
        loop.processEvents(QEventLoop::AllEvents, 50);
    }

    if (!future.isFinished()) {
        emit connection_tested(config.name, QStringLiteral("unreachable"),
            tr("Connection timed out"));
        return;
    }

    if (future.result()) {
        emit connection_tested(config.name, QStringLiteral("connected"),
            tr("Connection succeeded"));
        return;
    }

    QString status;
    QString message;
    switch (shared_browser->last_connection_status()) {
    case falcon::ConnectionStatus::AuthRejected:
        status = QStringLiteral("auth_rejected");
        message = tr("Authentication rejected (401/403), check credentials");
        break;
    case falcon::ConnectionStatus::Unreachable:
        status = QStringLiteral("unreachable");
        message = tr("Endpoint unreachable or timed out");
        break;
    default:
        status = QStringLiteral("failed");
        message = error_message.isEmpty()
                      ? tr("Connection failed") : error_message;
        break;
    }
    emit connection_tested(config.name, status, message);
}

bool StorageService::test_connection_supported(const QString& protocol) const {
    return falcon::BrowserFactory::is_supported(protocol.toLower().toStdString());
}

void StorageService::disconnect_storage(const QString& config_name) {
    std::shared_ptr<falcon::IResourceBrowser> browser;
    {
        QMutexLocker locker(&p_impl_->mutex);

        auto it = p_impl_->browsers.find(config_name);
        if (it != p_impl_->browsers.end()) {
            browser = std::move(it->second);
            p_impl_->browsers.erase(it);
        }

        p_impl_->connected[config_name] = false;
        p_impl_->current_paths.remove(config_name);
        p_impl_->search_indices.remove(config_name);
        ++p_impl_->search_index_generations[config_name];
    }

    if (browser) {
        QtConcurrent::run([browser]() {
            try {
                browser->disconnect();
            } catch (...) {
                // 忽略断开连接时的错误
            }
        });
    }

    emit disconnected(config_name);
}

bool StorageService::is_connected(const QString& config_name) const {
    return p_impl_->connected.value(config_name, false);
}

void StorageService::invalidate_search_index(const QString& config_name)
{
    QMutexLocker locker(&p_impl_->mutex);
    p_impl_->search_indices.remove(config_name);
    ++p_impl_->search_index_generations[config_name];
}

QStringList StorageService::connected_storages() const {
    QStringList result;
    for (auto it = p_impl_->connected.begin(); it != p_impl_->connected.end(); ++it) {
        if (it.value()) {
            result.append(it.key());
        }
    }
    return result;
}

void StorageService::save_config(const CloudStorageConfig& config) {
    QSettings settings;
    settings.beginGroup("CloudStorage");

    // 获取现有配置列表
    QList<QVariantMap> config_list;
    QByteArray array_data = settings.value("configs").toByteArray();
    if (!array_data.isEmpty()) {
        QJsonDocument doc = QJsonDocument::fromJson(array_data);
        if (doc.isArray()) {
            QJsonArray array = doc.array();
            for (const auto& val : array) {
                config_list.append(val.toObject().toVariantMap());
            }
        }
    }

    // 添加或更新配置
    QVariantMap config_map;
    config_map["name"] = config.name;
    config_map["protocol"] = config.protocol;
    config_map["endpoint"] = config.endpoint;
    config_map["access_key"] = config.access_key;
    config_map["secret_key"] = config.secret_key;
    config_map["region"] = config.region;
    config_map["bucket"] = config.bucket;

    // 检查是否已存在
    bool found = false;
    for (auto& item : config_list) {
        if (item["name"].toString() == config.name) {
            item = config_map;
            found = true;
            break;
        }
    }
    if (!found) {
        config_list.append(config_map);
    }

    // 保存
    QJsonArray array;
    for (const auto& item : config_list) {
        array.append(QJsonObject::fromVariantMap(item));
    }
    settings.setValue("configs", QJsonDocument(array).toJson());
    settings.endGroup();

    // 更新内存中的配置
    p_impl_->configs[config.name] = config;
}

QList<CloudStorageConfig> StorageService::load_configs() {
    QList<CloudStorageConfig> result;

    QSettings settings;
    settings.beginGroup("CloudStorage");
    QByteArray array_data = settings.value("configs").toByteArray();
    settings.endGroup();

    if (array_data.isEmpty()) {
        return result;
    }

    QJsonDocument doc = QJsonDocument::fromJson(array_data);
    if (!doc.isArray()) {
        return result;
    }

    QJsonArray array = doc.array();
    for (const auto& val : array) {
        QJsonObject obj = val.toObject();
        CloudStorageConfig config;
        config.name = obj["name"].toString();
        config.protocol = obj["protocol"].toString();
        config.endpoint = obj["endpoint"].toString();
        config.access_key = obj["access_key"].toString();
        config.secret_key = obj["secret_key"].toString();
        config.region = obj["region"].toString();
        config.bucket = obj["bucket"].toString();
        result.append(config);
    }

    return result;
}

void StorageService::remove_config(const QString& name) {
    // 断开连接
    if (is_connected(name)) {
        disconnect_storage(name);
    }

    {
        QMutexLocker locker(&p_impl_->mutex);
        p_impl_->configs.remove(name);
    }

    // 从设置中移除
    QSettings settings;
    settings.beginGroup("CloudStorage");
    QByteArray array_data = settings.value("configs").toByteArray();
    if (!array_data.isEmpty()) {
        QJsonDocument doc = QJsonDocument::fromJson(array_data);
        if (doc.isArray()) {
            QJsonArray array = doc.array();
            QJsonArray new_array;
            for (const auto& val : array) {
                QJsonObject obj = val.toObject();
                if (obj["name"].toString() != name) {
                    new_array.append(obj);
                }
            }
            settings.setValue("configs", QJsonDocument(new_array).toJson());
        }
    }
    settings.endGroup();
}

void StorageService::list_directory(const QString& config_name, const QString& path,
                                   ResourceListCallback callback) {
    // 在后台线程执行
    QtConcurrent::run([this, config_name, path, callback]() {
        auto browser = p_impl_->get_browser(config_name);
        if (!browser) {
            if (callback) {
                callback({});
            }
            emit error(config_name, tr("Browser not connected"));
            return;
        }

        try {
            // 转换路径
            std::string std_path = path.toStdString();

            // 列出目录（浏览器句柄串行化，见 browser_mutex 注释）
            QMutexLocker browser_lock(&p_impl_->browser_mutex);
            falcon::ListOptions options;
            options.show_hidden = false;
            options.sort_by = "name";

            std::vector<falcon::RemoteResource> resources =
                browser->list_directory(std_path, options);

            // 转换为 Qt 类型
            QList<RemoteResourceInfo> qt_resources;
            qt_resources.reserve(resources.size());

            for (const auto& res : resources) {
                qt_resources.append(to_qt_resource_info(res));
            }

            // 更新当前路径
            {
                QMutexLocker locker(&p_impl_->mutex);
                p_impl_->current_paths[config_name] = path;
            }

            if (callback) {
                callback(qt_resources);
            }

            emit directory_loaded(config_name, path, qt_resources);

        } catch (const std::exception& e) {
            QString error_msg = QString::fromStdString(e.what());
            emit error(config_name, error_msg);
        }
    });
}

std::shared_ptr<std::atomic_bool> StorageService::search_directory_tree(
    const QString& config_name, const QString& root_path,
    const QString& keyword, TreeSearchCallback callback,
    int max_directories, int max_depth) {
    const QString needle = keyword.trimmed();
    const QString normalized_root = QDir::cleanPath(
        root_path.isEmpty() ? QStringLiteral("/") : root_path);
    const int directory_limit = qMax(1, max_directories);
    const int depth_limit = qMax(0, max_depth);
    const auto canceled = std::make_shared<std::atomic_bool>(false);
    const auto implementation = p_impl_;
    [[maybe_unused]] const auto search_future = QtConcurrent::run(
        [implementation, config_name, normalized_root, needle, callback,
         directory_limit, depth_limit, canceled]() {
        QList<RemoteResourceInfo> matches;
        if (needle.isEmpty()) {
            if (callback) callback(matches, false, QString());
            return;
        }

        constexpr qint64 kIndexTtlMs = 5 * 60 * 1000;
        constexpr int kMaxIndexedEntries = 50000;
        auto matching_entries = [&needle](const QList<RemoteResourceInfo>& entries,
                                          bool* result_limit_reached) {
            QList<RemoteResourceInfo> results;
            results.reserve(qMin(entries.size(), 1000));
            for (const RemoteResourceInfo& entry : entries) {
                if (entry.name.contains(needle, Qt::CaseInsensitive) ||
                    entry.path.contains(needle, Qt::CaseInsensitive)) {
                    results.append(entry);
                    if (results.size() >= 1000) {
                        if (result_limit_reached) *result_limit_reached = true;
                        break;
                    }
                }
            }
            return results;
        };

        Impl::SearchIndexSnapshot cached_index;
        bool has_cached_index = false;
        quint64 index_generation = 0;
        {
            QMutexLocker locker(&implementation->mutex);
            index_generation = implementation->search_index_generations.value(config_name, 0);
            const auto it = implementation->search_indices.constFind(config_name);
            if (it != implementation->search_indices.cend() &&
                it->root_path == normalized_root &&
                it->max_directories >= directory_limit &&
                it->max_depth >= depth_limit &&
                QDateTime::currentMSecsSinceEpoch() - it->created_at_ms < kIndexTtlMs) {
                cached_index = it.value();
                has_cached_index = true;
            } else if (it != implementation->search_indices.cend()) {
                implementation->search_indices.remove(config_name);
            }
        }
        if (has_cached_index) {
            if (canceled->load()) return;
            bool result_limit_reached = false;
            matches = matching_entries(cached_index.entries, &result_limit_reached);
            if (!canceled->load() && callback) {
                callback(matches, cached_index.truncated || result_limit_reached,
                         cached_index.error);
            }
            return;
        }

        const auto browser = implementation->get_browser(config_name);
        if (!browser) {
            const QString message = QCoreApplication::translate(
                "StorageService", "Browser not connected");
            if (callback) callback(matches, false, message);
            return;
        }

        struct DirectoryEntry {
            QString path;
            int depth = 0;
        };
        std::deque<DirectoryEntry> pending;
        QSet<QString> visited;
        QList<RemoteResourceInfo> indexed_entries;
        indexed_entries.reserve(4096);
        pending.push_back({normalized_root, 0});
        visited.insert(normalized_root);
        QStringList errors;
        int scanned_directories = 0;
        int indexed_entry_count = 0;
        bool truncated = false;

        while (!pending.empty()) {
            if (canceled->load()) return;
            if (scanned_directories >= directory_limit ||
                indexed_entry_count >= kMaxIndexedEntries) {
                truncated = true;
                break;
            }

            const DirectoryEntry directory = pending.front();
            pending.pop_front();
            std::vector<falcon::RemoteResource> resources;
            try {
                QMutexLocker browser_lock(&implementation->browser_mutex);
                falcon::ListOptions options;
                options.show_hidden = false;
                options.sort_by = "name";
                resources = browser->list_directory(directory.path.toStdString(), options);
            } catch (const std::exception& exception) {
                errors.append(QString::fromStdString(exception.what()));
                ++scanned_directories;
                continue;
            }
            ++scanned_directories;

            for (const auto& resource : resources) {
                RemoteResourceInfo info = to_qt_resource_info(resource);
                if (info.path.isEmpty()) {
                    info.path = QDir::cleanPath(directory.path + QLatin1Char('/') + info.name);
                }
                indexed_entries.append(info);
                ++indexed_entry_count;
                if (indexed_entry_count >= kMaxIndexedEntries) {
                    truncated = true;
                    break;
                }

                if (resource.type != falcon::ResourceType::Directory) {
                    continue;
                }
                if (directory.depth >= depth_limit) {
                    truncated = true;
                    continue;
                }
                const QString child_path = info.path;
                if (!child_path.isEmpty() && !visited.contains(child_path)) {
                    visited.insert(child_path);
                    pending.push_back({child_path, directory.depth + 1});
                }
            }
        }

        if (!pending.empty()) truncated = true;
        if (canceled->load()) return;
        const QString error_message = errors.isEmpty()
            ? QString()
            : QCoreApplication::translate("StorageService",
                                          "Some cloud directories could not be searched.");
        Impl::SearchIndexSnapshot new_index;
        new_index.entries = std::move(indexed_entries);
        new_index.root_path = normalized_root;
        new_index.max_directories = directory_limit;
        new_index.max_depth = depth_limit;
        new_index.truncated = truncated;
        new_index.error = error_message;
        new_index.created_at_ms = QDateTime::currentMSecsSinceEpoch();
        bool index_stale = false;
        {
            QMutexLocker locker(&implementation->mutex);
            if (implementation->connected.value(config_name, false) &&
                implementation->search_index_generations.value(config_name, 0) ==
                    index_generation) {
                implementation->search_indices.insert(config_name, new_index);
            } else {
                index_stale = true;
            }
        }
        bool result_limit_reached = false;
        matches = matching_entries(new_index.entries, &result_limit_reached);
        if (callback) {
            const QString result_error = index_stale && new_index.error.isEmpty()
                ? QCoreApplication::translate(
                      "StorageService", "Cloud contents changed during indexing; search again.")
                : new_index.error;
            callback(matches, new_index.truncated || result_limit_reached || index_stale,
                     result_error);
        }
        });
    return canceled;
}

RemoteResourceInfo StorageService::get_resource_info(const QString& config_name, const QString& path) {
    auto browser = p_impl_->get_browser(config_name);
    if (!browser) {
        return RemoteResourceInfo();
    }

    try {
        std::string std_path = path.toStdString();
        QMutexLocker browser_lock(&p_impl_->browser_mutex);
        falcon::RemoteResource resource = browser->get_resource_info(std_path);
        return to_qt_resource_info(resource);
    } catch (...) {
        return RemoteResourceInfo();
    }
}

bool StorageService::create_directory(const QString& config_name, const QString& path) {
    auto browser = p_impl_->get_browser(config_name);
    if (!browser) {
        return false;
    }

    try {
        std::string std_path = path.toStdString();
        bool success = false;
        {
            QMutexLocker browser_lock(&p_impl_->browser_mutex);
            success = browser->create_directory(std_path, false);
        }
        if (success) invalidate_search_index(config_name);
        return success;
    } catch (...) {
        return false;
    }
}

bool StorageService::remove_resource(const QString& config_name, const QString& path, bool recursive) {
    auto browser = p_impl_->get_browser(config_name);
    if (!browser) {
        return false;
    }

    try {
        std::string std_path = path.toStdString();
        bool success = false;
        {
            QMutexLocker browser_lock(&p_impl_->browser_mutex);
            success = browser->remove(std_path, recursive);
        }
        if (success) invalidate_search_index(config_name);
        return success;
    } catch (...) {
        return false;
    }
}

bool StorageService::rename_resource(const QString& config_name, const QString& old_path, const QString& new_path) {
    auto browser = p_impl_->get_browser(config_name);
    if (!browser) {
        return false;
    }

    try {
        std::string std_old_path = old_path.toStdString();
        std::string std_new_path = new_path.toStdString();
        bool success = false;
        {
            QMutexLocker browser_lock(&p_impl_->browser_mutex);
            success = browser->rename(std_old_path, std_new_path);
        }
        if (success) invalidate_search_index(config_name);
        return success;
    } catch (...) {
        return false;
    }
}

bool StorageService::copy_resource(const QString& config_name, const QString& source_path, const QString& dest_path) {
    auto browser = p_impl_->get_browser(config_name);
    if (!browser) {
        return false;
    }

    try {
        std::string std_source_path = source_path.toStdString();
        std::string std_dest_path = dest_path.toStdString();
        bool success = false;
        {
            QMutexLocker browser_lock(&p_impl_->browser_mutex);
            success = browser->copy(std_source_path, std_dest_path);
        }
        if (success) invalidate_search_index(config_name);
        return success;
    } catch (...) {
        return false;
    }
}

QMap<QString, quint64> StorageService::get_quota_info(const QString& config_name) {
    auto browser = p_impl_->get_browser(config_name);
    if (!browser) {
        return QMap<QString, quint64>();
    }

    try {
        QMutexLocker browser_lock(&p_impl_->browser_mutex);
        std::map<std::string, uint64_t> quota = browser->get_quota_info();
        QMap<QString, quint64> result;

        for (const auto& [key, value] : quota) {
            result[QString::fromStdString(key)] = static_cast<quint64>(value);
        }

        return result;
    } catch (...) {
        return QMap<QString, quint64>();
    }
}

void StorageService::request_download(const QString& config_name, const QString& remote_path,
                                     const QString& local_path) {
    // 构建下载 URL
    CloudStorageConfig config = p_impl_->configs[config_name];

    QString url;
    if (config.protocol == "s3") {
        url = QString("s3://%1%2").arg(config.bucket, remote_path);
    } else if (config.protocol == "oss") {
        url = QString("oss://%1%2").arg(config.bucket, remote_path);
    } else if (config.protocol == "cos") {
        url = QString("cos://%1%2").arg(config.bucket, remote_path);
    } else if (config.protocol == "kodo" || config.protocol == "qiniu") {
        url = QString("kodo://%1%2").arg(config.bucket, remote_path);
    } else if (config.protocol == "upyun") {
        url = QString("upyun://%1%2").arg(config.bucket, remote_path);
    } else if (is_webdav_protocol(config.protocol)) {
        // WebDAV/网盘：端点 + 远端路径（dav(s):// scheme 由数据面插件承接）
        url = QString::fromStdString(p_impl_->build_connection_url(config)) +
              remote_path;
    } else {
        url = QString("%1://%2%3").arg(config.protocol, config.bucket, remote_path);
    }

    emit download_requested(url, local_path);
}

bool StorageService::upload_supported(const QString& config_name) const
{
    const auto browser = p_impl_->get_browser(config_name);
    return browser && browser->supports_upload();
}

void StorageService::upload_file(const QString& config_name, const QString& local_path,
                                 const QString& remote_path, UploadCallback callback) {
    // 在后台线程执行上传（todo UI-CLOUD-002/003：S3/WebDAV 浏览器已接
    // 写面——browser->upload_file 真实 PUT；未接能力的协议保持
    // UI-CLOUD-001 的明确「不支持」回报，零网络副作用）
    QtConcurrent::run([this, config_name, local_path, remote_path, callback]() {
        auto browser = p_impl_->get_browser(config_name);
        if (!browser) {
            if (callback) {
                QMetaObject::invokeMethod(this, [callback]() {
                    callback(false, QObject::tr("Browser not connected"));
                }, Qt::QueuedConnection);
            }
            emit error(config_name, QObject::tr("Browser not connected"));
            return;
        }

        if (!browser->supports_upload()) {
            const QString message = QObject::tr(
                "Upload is not supported by the current storage interface");
            if (callback) {
                QMetaObject::invokeMethod(this, [callback, message]() {
                    callback(false, message);
                }, Qt::QueuedConnection);
            }
            emit error(config_name, message);
            return;
        }

        const bool ok = [&]() {
            QMutexLocker browser_lock(&p_impl_->browser_mutex);
            return browser->upload_file(local_path.toStdString(),
                                        remote_path.toStdString());
        }();
        if (!ok) {
            const QString message = QObject::tr("Upload failed");
            if (callback) {
                QMetaObject::invokeMethod(this, [callback, message]() {
                    callback(false, message);
                }, Qt::QueuedConnection);
            }
            emit error(config_name, message);
            return;
        }
        invalidate_search_index(config_name);
        if (callback) {
            QMetaObject::invokeMethod(this, [callback]() {
                callback(true, {});
            }, Qt::QueuedConnection);
        }
    });
}

} // namespace falcon::desktop
