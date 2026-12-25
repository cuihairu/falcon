#include "global_search_service.hpp"

#include "utils/url_detector.hpp"

#include <QCoreApplication>
#include <QFileInfo>
#include <QUrl>

namespace falcon::desktop {

namespace {

QString task_name(const falcon::daemon::rpc::TaskSnapshot& task)
{
    const QString output = QString::fromStdString(task.output_path);
    const QString url = QString::fromStdString(task.url);
    QString name = QFileInfo(output).fileName();
    if (name.isEmpty()) name = QFileInfo(QUrl(url).path()).fileName();
    return name.isEmpty() ? url : name;
}

QString translated(const char* text)
{
    return QCoreApplication::translate("GlobalSearchService", text);
}

} // namespace

GlobalSearchResponse GlobalSearchService::search(
    const QString& query, GlobalSearchCategory category,
    const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks,
    const QList<RemoteResourceInfo>& cloud_entries,
    const QVector<PairedDevice>& paired_devices,
    const QVector<NasNode>& nas_nodes,
    const QStringList& link_favorites,
    const QVector<ShareRecord>& share_records,
    const QVector<SyncedDownloadRecord>& synced_downloads)
{
    GlobalSearchResponse response;
    const QString needle = query.trimmed();
    if (needle.isEmpty()) {
        response.empty_message = translated("输入关键词搜索下载、云盘和设备，或粘贴下载链接");
        return response;
    }

    const auto matches = [&needle](const QString& value) {
        return value.contains(needle, Qt::CaseInsensitive);
    };
    const auto append = [&response](const QString& title, const QString& detail,
                                    const QString& action, const QString& value) {
        constexpr int kMaxResults = 10;
        if (response.results.size() < kMaxResults) {
            response.results.append(GlobalSearchResult{title, detail, action, value});
        }
    };

    const auto append_downloads = [&](int limit) {
        int added = 0;
        for (const auto& task : tasks) {
            const QString output = QString::fromStdString(task.output_path);
            const QString url = QString::fromStdString(task.url);
            const QString name = task_name(task);
            if (matches(name) || matches(output) || matches(url)) {
                append(name, translated("下载任务 · %1").arg(output.isEmpty() ? url : output),
                       QStringLiteral("download"), name);
                ++added;
            }
            if (added >= limit || response.results.size() >= 10) break;
        }
    };

    const auto append_cloud = [&](int limit) {
        int added = 0;
        for (const auto& entry : cloud_entries) {
            if (matches(entry.name) || matches(entry.path)) {
                append(entry.name, translated("云盘 · %1").arg(entry.path),
                       QStringLiteral("cloud"), entry.path);
                if (++added >= limit || response.results.size() >= 10) break;
            }
        }
    };

    const auto append_devices = [&](int limit) {
        int added = 0;
        for (const auto& device : paired_devices) {
            if (matches(device.name) || matches(device.platform) || matches(device.id)) {
                append(device.name, translated("已配对设备 · %1").arg(device.platform),
                       QStringLiteral("device"), device.id);
                if (++added >= limit || response.results.size() >= 10) return;
            }
        }
        for (const auto& node : nas_nodes) {
            if (matches(node.name) || matches(node.protocol) || matches(node.endpoint)) {
                append(node.name, translated("NAS 节点 · %1").arg(node.endpoint),
                       QStringLiteral("nas"), node.id);
                if (++added >= limit || response.results.size() >= 10) return;
            }
        }
    };

    const auto append_favorites = [&](int limit) {
        int added = 0;
        for (const auto& url : link_favorites) {
            if (matches(url)) {
                append(url, translated("网址收藏 · 点击后进入下载确认"),
                       QStringLiteral("link"), url);
                if (++added >= limit || response.results.size() >= 10) break;
            }
        }
    };

    const auto append_history = [&](int limit) {
        append_downloads(qMax(1, limit / 2));
        int added = 0;
        for (const auto& record : share_records) {
            if (matches(record.content) || matches(record.target)) {
                append(record.content,
                       translated("传送历史 · %1 · %2").arg(record.target, record.status),
                       QStringLiteral("share"), record.id);
                if (++added >= limit || response.results.size() >= 10) return;
            }
        }
        for (const auto& record : synced_downloads) {
            if (matches(record.name) || matches(record.device)) {
                append(record.name,
                       translated("同步下载记录 · %1 · %2").arg(record.device, record.state),
                       QStringLiteral("download"), record.name);
                if (++added >= limit || response.results.size() >= 10) return;
            }
        }
    };

    switch (category) {
    case GlobalSearchCategory::All: {
        const UrlInfo url_info = UrlDetector::parse_url(needle);
        if (url_info.is_valid) {
            // UIP-006: link hit offers both New download and Copy link rows.
            append(translated("添加下载链接"), url_info.original_url,
                   QStringLiteral("link"), url_info.original_url);
            append(translated("复制链接"), url_info.original_url,
                   QStringLiteral("copylink"), url_info.original_url);
        }
        append_downloads(2);
        append_cloud(2);
        append_devices(2);
        append_favorites(2);
        append_history(1);
        break;
    }
    case GlobalSearchCategory::Links: {
        const UrlInfo url_info = UrlDetector::parse_url(needle);
        if (url_info.is_valid) {
            append(translated("添加下载链接"), url_info.original_url,
                   QStringLiteral("link"), url_info.original_url);
        }
        break;
    }
    case GlobalSearchCategory::Cloud:
        append_cloud(10);
        break;
    case GlobalSearchCategory::Downloads:
        append_downloads(10);
        break;
    case GlobalSearchCategory::Devices:
        append_devices(10);
        break;
    case GlobalSearchCategory::Favorites:
        append_favorites(10);
        break;
    case GlobalSearchCategory::History:
        append_history(10);
        break;
    }

    response.empty_message = translated("没有找到匹配内容");
    if (category == GlobalSearchCategory::Cloud) {
        response.empty_message = translated("没有找到匹配项；搜索范围受当前连接及递归深度限制。");
    } else if (category == GlobalSearchCategory::Links) {
        response.empty_message = translated("粘贴 Falcon 支持的下载链接后，可在这里确认并新建任务。");
    }
    return response;
}

} // namespace falcon::desktop
