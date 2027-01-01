#include "services/media_catalog.hpp"
#include "services/media_lookup.hpp"
#include "services/media_playback.hpp"
#include <QFileSystemWatcher>

#include <QDir>
#include <QFutureWatcher>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <utility>

namespace falcon::desktop::media {

QStringList favorite_paths()
{
    return QSettings().value("favorites/paths").toStringList();
}

void set_favorite(const QString& path, bool enabled)
{
    auto list = favorite_paths();
    if (enabled && !list.contains(path)) list.append(path);
    if (!enabled) list.removeAll(path);
    QSettings().setValue("favorites/paths", list);
}

Catalog::Catalog(QObject* parent, QString storage, QNetworkAccessManager* network, SecretAccess secrets)
    : QObject(parent), storage_(std::move(storage)), delay_(new QTimer(this))
{
    if (storage_.isEmpty()) {
        const auto data = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        if (!data.isEmpty()) storage_ = QDir(data).filePath("media-library");
    }
    QSettings settings;
    local_ = settings.value("library/readNfo", true).toBool();
    roots_ = settings.value("library/roots").toStringList();
    delay_->setSingleShot(true);
    delay_->setInterval(80);
    connect(delay_, &QTimer::timeout, this, &Catalog::start);
    lookup_ = new Lookup(this, network, std::move(secrets));
}

Catalog::~Catalog()
{
    if (running_) running_->store(true);
}

const Entry* Catalog::find(const QString& path) const
{
    auto it = positions_.constFind(path_key(path));
    return it == positions_.cend() ? nullptr : &snapshot_.files.at(it.value());
}

Lookup* Catalog::lookup()
{
    return lookup_;
}

bool Catalog::busy() const
{
    return pending_ || running_ != nullptr;
}

void Catalog::set_completed(QStringList paths)
{
    std::sort(paths.begin(), paths.end());
    paths.removeDuplicates();
    if (completed_ == paths) return;
    completed_ = std::move(paths);
    if (!active_ && completed_.isEmpty()) return;
    active_ = true;
    // Let an existing pass finish. Even when a task is removed on the next
    // poll, a video we already saw still belongs in the independent index.
    pending_ = true;
    if (!running_) delay_->start();
    emit state_changed();
}

void Catalog::discard_snapshot()
{
    positions_.clear();
    snapshot_ = {};
    emit changed();
}

void Catalog::set_roots(QStringList paths)
{
    QStringList roots;
    QSet<QString> seen;
    for (const auto& path : paths) {
        if (path.isEmpty() || path.startsWith(':') || !QDir::isAbsolutePath(path)) continue;
        const auto key = path_key(path);
        if (seen.contains(key)) continue;
        seen.insert(key);
        roots.append(QDir::cleanPath(path));
    }
    if (roots_ == roots) return;
    changes_.clear();
    roots_ = std::move(roots);
    QSettings().setValue("library/roots", roots_);
    rescan();
    discard_snapshot();
    emit settings_changed();
}

void Catalog::set_local(bool enabled)
{
    if (local_ == enabled) return;
    local_ = enabled;
    QSettings().setValue("library/readNfo", local_);
    rescan();
    discard_snapshot();
    emit settings_changed();
}

void Catalog::activate()
{
    if (!active_) rescan();
}

void Catalog::rescan(bool force)
{
    active_ = true;
    pending_ = true;
    force_ |= force;
    if (running_) running_->store(true);
    else delay_->start();
    emit state_changed();
}

void Catalog::clear_art()
{
    clear_art_ = true;
    rescan();
}

bool Catalog::edit(const Entry& file, Edits fields, const QString& artwork_path)
{
    const auto* entry = find(file.path);
    if (!entry || entry->fingerprint != file.fingerprint) return false;
    auto& change = changes_[path_key(file.path)];
    change.edits = std::move(fields);
    change.artwork_path = artwork_path;
    change.fingerprint = file.fingerprint;
    rescan();
    return true;
}

bool Catalog::confirm(const Entry& file, Match candidate, QByteArray artwork)
{
    const auto* entry = find(file.path);
    if (!entry || entry->fingerprint != file.fingerprint || entry->edits.locked
        || (!candidate.manual && entry->match.manual)) return false;
    auto& change = changes_[path_key(file.path)];
    if (change.edits && change.edits->locked) return false;
    change.match = std::move(candidate);
    change.artwork_bytes = std::move(artwork);
    change.fingerprint = file.fingerprint;
    rescan();
    return true;
}

void Catalog::drop_pending_matches()
{
    bool dropped = false;
    for (auto it = changes_.begin(); it != changes_.end();) {
        if (it->match) {
            it->match.reset();
            it->artwork_bytes.clear();
            dropped = true;
        }
        if (!it->edits) it = changes_.erase(it);
        else ++it;
    }
    if (dropped) rescan();
}

void Catalog::select_subtitle(const QString& path, const QString& subtitle)
{
    const auto* file = find(path);
    if (file && file->subtitles.contains(subtitle)) selected_subtitle_ = subtitle;
    else selected_subtitle_.clear();
}

QStringList Catalog::mpv_arguments(const QString& path)
{
    const auto* file = find(path);
    if (!file || !file->available) return {"--", QDir::toNativeSeparators(path)};
    auto directory = progress_directory(storage_, *file);
    if (!directory.isEmpty() && !QDir().mkpath(directory)) directory.clear();
    if (!directory.isEmpty()) {
        if (!progress_) {
            progress_ = new QFileSystemWatcher(this);
            connect(progress_, &QFileSystemWatcher::directoryChanged, this, [this] {
                pending_ = true;
                if (!running_) delay_->start();
            });
        }
        const auto active = progress_->directories();
        if (!active.contains(directory)) {
            if (active.size() >= 16) progress_->removePath(active.first());
            progress_->addPath(directory);
        }
    }
    return playback_arguments(*file, std::exchange(selected_subtitle_, QString{}), directory);
}

void Catalog::cancel()
{
    pending_ = false;
    force_ = false;
    changes_.clear();
    clear_art_ = false;
    delay_->stop();
    if (running_) running_->store(true);
    snapshot_.cancelled = true;
    emit state_changed();
}

void Catalog::start()
{
    if (running_ || !pending_) return;
    pending_ = false;
    ScanRequest request;
    request.storage = storage_;
    request.completed = completed_;
    request.roots = roots_;
    request.local = local_;
    request.refresh = std::exchange(force_, false);
    request.clear_art = clear_art_;
    request.changes = changes_;
    running_ = request.cancelled;
    auto* watcher = new QFutureWatcher<ScanResult>(this);
    connect(watcher, &QFutureWatcher<ScanResult>::finished, this, [this, watcher] {
        const bool obsolete = running_->load();
        running_.reset();
        watcher->deleteLater();
        if (!obsolete) {
            changes_.clear();
            clear_art_ = false;
            auto result = watcher->result();
            if (!result.error.isEmpty()) {
                snapshot_.error = result.error;
                snapshot_.cancelled = false;
            } else if (!result.cancelled) {
                snapshot_ = std::move(result);
                positions_.clear();
                for (int i = 0; i < snapshot_.files.size(); ++i)
                    positions_.insert(path_key(snapshot_.files.at(i).path), i);
                emit changed();
            }
        }
        if (pending_) delay_->start();
        emit state_changed();
    });
    watcher->setFuture(QtConcurrent::run([request] { return scan(request); }));
}
} // namespace falcon::desktop::media
