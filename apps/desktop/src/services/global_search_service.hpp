#pragma once

#include <QList>
#include <QString>
#include <QStringList>
#include <QVector>

#include <rpc/aria2_snapshots.hpp>

#include "local_store.hpp"
#include "storage_service.hpp"

namespace falcon::desktop {

enum class GlobalSearchCategory : int {
    All,
    Links,
    Cloud,
    Downloads,
    Devices,
    Favorites,
    History
};

struct GlobalSearchResult {
    QString title;
    QString detail;
    QString action;
    QString value;
};

struct GlobalSearchResponse {
    QList<GlobalSearchResult> results;
    QString empty_message;
};

class GlobalSearchService final {
public:
    static GlobalSearchResponse search(
        const QString& query, GlobalSearchCategory category,
        const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks,
        const QList<RemoteResourceInfo>& cloud_entries,
        const QVector<PairedDevice>& paired_devices,
        const QVector<NasNode>& nas_nodes,
        const QStringList& link_favorites,
        const QVector<ShareRecord>& share_records,
        const QVector<SyncedDownloadRecord>& synced_downloads);
};

} // namespace falcon::desktop
