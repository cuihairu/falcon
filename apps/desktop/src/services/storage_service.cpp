/**
 * @file storage_service.cpp
 * @brief Cloud storage service bridge between the Desktop UI and libfalcon-storage
 * @author Falcon Team
 * @date 2025-12-21
 */

#include "storage_service.hpp"
#include "detail/storage_connection_runner.hpp"
#include <QSettings>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonDocument>
#include <QThread>
#include <QMutexLocker>
#include <QMutex>
#include <QFuture>
#include <QPointer>
#include <QDir>
#include <QDateTime>
#include <QSet>
#include <QtConcurrent>
#include <algorithm>
#include <deque>
#include <functional>
#include <vector>
#include <chrono>

#include <falcon/storage/resource_browser.hpp>

namespace falcon::desktop {

// ============================================================================
// Type conversion helpers
// ============================================================================

namespace {

/**
 * @brief Convert libfalcon::RemoteResource to Qt::RemoteResourceInfo
 */
RemoteResourceInfo to_qt_resource_info(const falcon::RemoteResource& resource) {
    RemoteResourceInfo info;

    info.name = QString::fromStdString(resource.name);
    info.path = QString::fromStdString(resource.path);
    info.size = static_cast<qint64>(resource.size);

    // Map the resource type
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
 * @brief Check whether a protocol belongs to the WebDAV family (handled by WebDavBrowser)
 */
bool is_webdav_protocol(const QString& protocol) {
    return protocol == "webdav" || protocol == "dav" ||
           protocol == "davs" || protocol == "webdavs";
}

/**
 * @brief Convert Qt::CloudStorageConfig into libfalcon connection options
 */
std::map<std::string, std::string> to_connection_options(const CloudStorageConfig& config) {
    std::map<std::string, std::string> options;

    if (is_webdav_protocol(config.protocol)) {
        // WebDAV / cloud drives: reuse Access Key as username and Secret Key as password
        options["username"] = config.access_key.toStdString();
        options["password"] = config.secret_key.toStdString();
        return options;
    }

    if (config.protocol.compare(QStringLiteral("sftp"), Qt::CaseInsensitive) == 0) {
        // SFTP: reuse Access Key as username and Secret Key as password (empty falls back
        // to the local default key); no node field for a private key path yet, so the browser probes defaults
        options["username"] = config.access_key.toStdString();
        options["password"] = config.secret_key.toStdString();
        return options;
    }

    if (config.protocol.compare(QStringLiteral("smb"), Qt::CaseInsensitive) == 0) {
        // SMB: reuse Access Key as username and Secret Key as password; Region
        // is reused as the domain (the domain;user part, may be empty)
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

    // Configuration and connection state
    QMap<QString, CloudStorageConfig> configs;
    std::map<QString, std::shared_ptr<falcon::IResourceBrowser>> browsers;
    QMap<QString, bool> connected;
    QMutex mutex;
    // Serialize browser operations: one browser instance owns one curl handle, so two workers
    // using it concurrently is undefined behavior (list_directory and a pending upload launched
    // in the same frame after connect triggered CURLE_FAILED_INIT / segfault, cf. UI-CLOUD-004).
    // Lock order is always browser_mutex -> mutex, never the reverse
    QMutex browser_mutex;

    // Current path cache
    QMap<QString, QString> current_paths;
    QMap<QString, SearchIndexSnapshot> search_indices;
    QMap<QString, quint64> search_index_generations;

    // Background workers hold raw Impl pointers; track their futures so the
    // service destructor can drain them before mutexes and browsers are torn down.
    QMutex worker_futures_mutex;
    std::vector<QFuture<void>> worker_futures;

    void track_worker(QFuture<void> future) {
        QMutexLocker locker(&worker_futures_mutex);
        worker_futures.erase(
            std::remove_if(worker_futures.begin(), worker_futures.end(),
                           [](const QFuture<void>& f) { return f.isFinished(); }),
            worker_futures.end());
        worker_futures.push_back(std::move(future));
    }

    void wait_for_workers() {
        std::vector<QFuture<void>> pending;
        {
            QMutexLocker locker(&worker_futures_mutex);
            pending.swap(worker_futures);
        }
        for (auto& future : pending) {
            future.waitForFinished();
        }
    }

    /**
     * @brief Get or create the browser for a configuration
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
     * @brief Build the connection URL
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

        // SFTP: endpoint is the full URL (sftp://[user[:pass]@]host[:port]/base;
        // bare host:port gets an sftp:// prefix) for SftpUrlParser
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

        // SMB: endpoint is the full URL (smb://[domain;][user[:pass]@]
        // host[:port]/share[/path]; bare host[:port][/share] gets an smb://
        // prefix) for SmbUrlParser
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

        // WebDAV family: endpoint is the full endpoint (preset template or http(s)://),
        // rewritten to dav/davs scheme for WebDavUrlParser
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
// StorageService implementation
// ============================================================================

StorageService::StorageService(QObject* parent)
    : QObject(parent)
    , p_impl_(QSharedPointer<Impl>::create()) {

    // Load saved configurations
    auto configs = load_configs();
    for (const auto& config : configs) {
        p_impl_->configs[config.name] = config;
        p_impl_->connected[config.name] = false;
    }
}

StorageService::~StorageService()
{
    // Wait for in-flight background workers before p_impl_ is released: they lock
    // Impl mutexes and touch browser handles owned by Impl.
    p_impl_->wait_for_workers();
}

bool StorageService::connect_storage(const CloudStorageConfig& config) {
    {
        QMutexLocker locker(&p_impl_->mutex);
        p_impl_->configs[config.name] = config;
    }

    // Create a browser instance
    auto browser = falcon::BrowserFactory::create_browser(config.protocol.toStdString());
    if (!browser) {
        emit error(config.name,
            tr("Unsupported protocol: %1").arg(config.protocol));
        return false;
    }
    auto shared_browser = std::shared_ptr<falcon::IResourceBrowser>(std::move(browser));

    // Build the connection URL
    std::string url = p_impl_->build_connection_url(config);
    if (url.empty()) {
        emit error(config.name,
            tr("Failed to build connection URL"));
        return false;
    }

    // Convert connection options
    auto options = to_connection_options(config);

    // On timeout only the result is discarded; the worker owns its browser and arguments
    const auto outcome = detail::run_connection_attempt(
        [shared_browser, url, options]() {
            return shared_browser->connect(url, options);
        }, std::chrono::seconds(30));

    if (!outcome.completed || !outcome.success) {
        QString error_message = outcome.error_message;
        if (error_message.isEmpty()) {
            error_message = outcome.completed
                ? tr("Connection failed")
                : tr("Connection timed out; the background result was discarded");
        }
        emit error(config.name, error_message);
        return false;
    }

    // Store the browser instance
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
    // Pure probe: a standalone browser instance (not registered, not in the config map),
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

    const auto outcome = detail::run_connection_attempt(
        [shared_browser, url, options]() {
            return shared_browser->connect(url, options);
        }, std::chrono::seconds(30));

    // Probe requests carry a 10s timeout; this 30s cap is only a safety net.
    // On timeout the result is discarded and the worker finishes safely on its own browser.
    if (!outcome.completed) {
        emit connection_tested(config.name, QStringLiteral("unreachable"),
            tr("Connection timed out"));
        return;
    }

    if (outcome.success) {
        emit connection_tested(config.name, QStringLiteral("connected"),
            tr("Connection succeeded"));
        return;
    }

    QString status;
    QString message = outcome.error_message;
    switch (shared_browser->last_connection_status()) {
    case falcon::ConnectionStatus::AuthRejected:
        status = QStringLiteral("auth_rejected");
        if (message.isEmpty()) message = tr("Authentication rejected (401/403), check credentials");
        break;
    case falcon::ConnectionStatus::Unreachable:
        status = QStringLiteral("unreachable");
        if (message.isEmpty()) message = tr("Endpoint unreachable or timed out");
        break;
    default:
        status = QStringLiteral("failed");
        if (message.isEmpty()) message = tr("Connection failed");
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
        p_impl_->track_worker(QtConcurrent::run([browser]() {
            try {
                browser->disconnect();
            } catch (...) {
                // Ignore errors raised while disconnecting
            }
        }));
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

    // Get the list of configurations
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

    // Add or update a configuration
    QVariantMap config_map;
    config_map["name"] = config.name;
    config_map["protocol"] = config.protocol;
    config_map["endpoint"] = config.endpoint;
    config_map["access_key"] = config.access_key;
    config_map["secret_key"] = config.secret_key;
    config_map["region"] = config.region;
    config_map["bucket"] = config.bucket;

    // Check whether it already exists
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

    // Persist
    QJsonArray array;
    for (const auto& item : config_list) {
        array.append(QJsonObject::fromVariantMap(item));
    }
    settings.setValue("configs", QJsonDocument(array).toJson());
    settings.endGroup();

    // Update the in-memory configuration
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
    // Disconnect
    if (is_connected(name)) {
        disconnect_storage(name);
    }

    {
        QMutexLocker locker(&p_impl_->mutex);
        p_impl_->configs.remove(name);
    }

    // Remove from settings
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
    // Run in the background thread. Capture Impl and QObject via QPointer so
    // destruction cannot race with an in-flight worker.
    Impl* impl = p_impl_.data();
    QPointer<StorageService> self(this);
    p_impl_->track_worker(QtConcurrent::run([impl, self, config_name, path, callback]() {
        auto browser = impl->get_browser(config_name);
        if (!browser) {
            if (callback) {
                callback({});
            }
            if (self) {
                emit self->error(config_name, QObject::tr("Browser not connected"));
            }
            return;
        }

        try {
            // Convert the path
            std::string std_path = path.toStdString();

            // List the directory (browser handle serialized, see browser_mutex)
            QMutexLocker browser_lock(&impl->browser_mutex);
            falcon::ListOptions options;
            options.show_hidden = false;
            options.sort_by = "name";

            std::vector<falcon::RemoteResource> resources =
                browser->list_directory(std_path, options);

            // Convert to Qt types
            QList<RemoteResourceInfo> qt_resources;
            qt_resources.reserve(resources.size());

            for (const auto& res : resources) {
                qt_resources.append(to_qt_resource_info(res));
            }

            // Update the current path
            {
                QMutexLocker locker(&impl->mutex);
                impl->current_paths[config_name] = path;
            }

            if (callback) {
                callback(qt_resources);
            }

            if (self) {
                emit self->directory_loaded(config_name, path, qt_resources);
            }

        } catch (const std::exception& e) {
            QString error_msg = QString::fromStdString(e.what());
            if (self) {
                emit self->error(config_name, error_msg);
            }
        }
    }));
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
    // Build the download URL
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
        // WebDAV / cloud drives: endpoint + remote path (dav(s):// handled by the data-plane plugin)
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
    // Run the upload on a background thread (todo UI-CLOUD-002/003: S3/WebDAV browsers
    // implement browser->upload_file with a real PUT; protocols without write support
    // keep the explicit unsupported report from UI-CLOUD-001 with zero network side effects)
    Impl* impl = p_impl_.data();
    QPointer<StorageService> self(this);
    p_impl_->track_worker(QtConcurrent::run(
        [impl, self, config_name, local_path, remote_path, callback]() {
        auto browser = impl->get_browser(config_name);
        if (!browser) {
            const QString message = QObject::tr("Browser not connected");
            if (callback && self) {
                QMetaObject::invokeMethod(self, [callback, message]() {
                    callback(false, message);
                }, Qt::QueuedConnection);
            }
            if (self) emit self->error(config_name, message);
            return;
        }

        if (!browser->supports_upload()) {
            const QString message = QObject::tr(
                "Upload is not supported by the current storage interface");
            if (callback && self) {
                QMetaObject::invokeMethod(self, [callback, message]() {
                    callback(false, message);
                }, Qt::QueuedConnection);
            }
            if (self) emit self->error(config_name, message);
            return;
        }

        const bool ok = [&]() {
            QMutexLocker browser_lock(&impl->browser_mutex);
            return browser->upload_file(local_path.toStdString(),
                                        remote_path.toStdString());
        }();
        if (!ok) {
            const QString message = QObject::tr("Upload failed");
            if (callback && self) {
                QMetaObject::invokeMethod(self, [callback, message]() {
                    callback(false, message);
                }, Qt::QueuedConnection);
            }
            if (self) emit self->error(config_name, message);
            return;
        }
        if (self) self->invalidate_search_index(config_name);
        if (callback && self) {
            QMetaObject::invokeMethod(self, [callback]() {
                callback(true, {});
            }, Qt::QueuedConnection);
        }
    }));
}

} // namespace falcon::desktop
