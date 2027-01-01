#pragma once

#include "services/media_nfo.hpp"

#include <QHash>
#include <QImage>
#include <QList>
#include <QStringList>

#include <atomic>
#include <memory>

namespace falcon::desktop::media {

// User values and provider matches are persisted apart from local sidecars.
// Refreshing a changed NFO therefore never writes over a user's correction.
struct Edits {
    QString title;
    QString plot;
    QString collection;
    QString version_group;
    QString poster_key;
    std::optional<int> year;
    bool locked = false;
};

struct Match {
    QString provider;
    QString id;
    QString title;
    QString plot;
    std::optional<int> year;
    bool series = false;
    bool manual = false;
    QString poster_key;
};

struct Change {
    std::optional<Edits> edits;
    std::optional<Match> match;
    QString artwork_path;
    QByteArray artwork_bytes;
    QString fingerprint;
};

struct Entry {
    QString path;
    bool downloaded = false;
    bool discovered = false;
    bool available = false;
    qint64 bytes = 0;
    qint64 modified = 0;
    QString fingerprint;
    QString poster_key;
    NfoMetadata info;
    bool identified = false;
    bool has_nfo = false;
    QStringList subtitles;
    int resume_seconds = 0;
    Edits edits;
    Match match;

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
    QHash<QString, Change> changes;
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
