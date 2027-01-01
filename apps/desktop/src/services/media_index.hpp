#pragma once

#include "services/media_nfo.hpp"

#include <QImage>
#include <QList>
#include <QStringList>

#include <atomic>
#include <memory>

namespace falcon::desktop::media {

struct Entry {
    QString path;
    bool downloaded = false;
    bool available = false;
    qint64 bytes = 0;
    qint64 modified = 0;
    QString fingerprint;
    QString poster_key;
    NfoMetadata info;
    bool identified = false;

    QString title() const;
    QString caption() const;
    QString group_key() const;
    bool matches(const QString& text) const;
};

struct ScanRequest {
    QString storage;
    QStringList roots;
    QStringList completed;
    bool local = true;
    bool refresh = false;
    bool clear_art = false;
    std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
};

struct ScanResult {
    QList<Entry> files;
    QStringList offline_roots;
    QString error;
    bool cancelled = false;
    int updated = 0;
};

// All disk operations run on a worker. The caller owns cancellation, no GUI references.
ScanResult scan(const ScanRequest& request);
QString path_key(const QString& path);
QImage load_poster(const QString& storage, const QString& key);
} // namespace falcon::desktop::media
