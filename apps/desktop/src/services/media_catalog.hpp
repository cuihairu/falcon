#pragma once

#include "services/media_index.hpp"

#include <QHash>
#include <QObject>

class QTimer;

namespace falcon::desktop::media {

// Owns one writer. New root/permission choices invalidate the old generation
// immediately, even when its completion signal is already queued.
class Catalog final : public QObject {
    Q_OBJECT

public:
    explicit Catalog(QObject* parent = nullptr, QString storage = {});
    ~Catalog() override;

    const QString& storage() const { return storage_; }
    const QStringList& roots() const { return roots_; }
    const ScanResult& snapshot() const { return snapshot_; }
    const Entry* find(const QString& path) const;
    bool local() const { return local_; }
    bool busy() const;

    void set_completed(QStringList paths);
    void set_roots(QStringList paths);
    void set_local(bool enabled);
    void activate();
    void rescan(bool force = false);
    void cancel();
    void clear_art();

signals:
    void changed();
    void state_changed();
    void settings_changed();

private:
    void start();
    void discard_snapshot();
    QString storage_;
    QStringList roots_;
    QStringList completed_;
    bool local_ = true;
    bool active_ = false;
    bool pending_ = false;
    bool force_ = false;
    bool clear_art_ = false;
    QTimer* delay_ = nullptr;
    std::shared_ptr<std::atomic<bool>> running_;
    ScanResult snapshot_;
    QHash<QString, int> positions_;
};

QStringList favorite_paths();
void set_favorite(const QString& path, bool enabled);

} // namespace falcon::desktop::media
