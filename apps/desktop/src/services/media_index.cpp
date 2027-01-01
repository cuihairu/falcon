#include "services/media_index.hpp"
#include "services/media_playback.hpp"

#include "services/completed_file_policy.hpp"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDirIterator>
#include <QFile>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

#include <algorithm>
#include <map>

namespace falcon::desktop::media {
namespace {
constexpr qint64 max_index_bytes = 32 * 1024 * 1024;
constexpr int max_entries = 50000;
constexpr qint64 max_art_bytes = 16 * 1024 * 1024;
constexpr qint64 max_art_pixels = 24000000;
constexpr int schema = 1;

bool video_file(const QString& path)
{
    return completed_file_policy::kind_of(path.toStdString()) == completed_file_policy::Kind::Video;
}

QString digest(const QString& value)
{
    return QString::fromLatin1(QCryptographicHash::hash(value.toUtf8(), QCryptographicHash::Sha256).toHex());
}

QString stamp(const QFileInfo& f)
{
    if (f.filePath().isEmpty() || f.isSymLink() || !f.isFile()) return {};
    return f.absoluteFilePath() + ':' + QString::number(f.size()) + ':'
        + QString::number(f.lastModified().toMSecsSinceEpoch());
}

QJsonObject write_edits(const Edits& edits)
{
    return {{"title", edits.title}, {"plot", edits.plot}, {"year", edits.year.value_or(-1)},
            {"collection", edits.collection}, {"versions", edits.version_group},
            {"locked", edits.locked}, {"poster", edits.poster_key}};
}

Edits read_edits(const QJsonObject& obj)
{
    Edits value;
    value.title = obj.value("title").toString().left(512);
    value.plot = obj.value("plot").toString().left(16384);
    value.collection = obj.value("collection").toString().left(128);
    value.version_group = obj.value("versions").toString().left(128);
    value.locked = obj.value("locked").toBool();
    if (int year = obj.value("year").toInt(-1); year > 0 && year <= 9999) value.year = year;
    const auto key = obj.value("poster").toString();
    if (key.startsWith("user:")) value.poster_key = key;
    return value;
}

QJsonObject write_match(const Match& match)
{
    return {{"provider", match.provider}, {"id", match.id}, {"title", match.title},
            {"plot", match.plot}, {"year", match.year.value_or(-1)}, {"series", match.series},
            {"manual", match.manual}, {"poster", match.poster_key}};
}

Match read_match(const QJsonObject& obj)
{
    Match result;
    result.provider = obj.value("provider").toString().left(32);
    result.id = obj.value("id").toString().left(64);
    result.title = obj.value("title").toString().left(512);
    result.plot = obj.value("plot").toString().left(16384);
    result.series = obj.value("series").toBool();
    result.manual = obj.value("manual").toBool();
    result.poster_key = obj.value("poster").toString().left(64);
    if (int year = obj.value("year").toInt(-1); year > 0 && year <= 9999) result.year = year;
    return result;
}

// Apply only to the published snapshot, after committing the unmerged fields.
void merge_metadata(Entry& item)
{
    auto& info = item.info;
    const auto& online = item.match;
    const auto& user = item.edits;
    item.has_nfo = item.identified;
    if (!online.id.isEmpty()) {
        auto& title = online.series ? info.show_title : info.title;
        if (title.isEmpty() || (!item.has_nfo && online.series)) title = online.title;
        if (!info.year) info.year = online.year;
        if (info.plot.isEmpty()) info.plot = online.plot;
        if (item.poster_key.isEmpty()) item.poster_key = online.poster_key;
        if (!online.series) info.ids.emplace(online.provider, online.id);
        item.identified = true;
    }
    if (!user.title.isEmpty()) {
        auto& title = info.show_title.isEmpty() ? info.title : info.show_title;
        title = user.title;
        item.identified = true;
    }
    if (user.year) info.year = user.year;
    if (!user.plot.isEmpty()) info.plot = user.plot;
    if (!user.poster_key.isEmpty()) item.poster_key = user.poster_key;
}

QJsonObject serialize(const Entry& item)
{
    QJsonObject ids;
    for (const auto& pair : item.info.ids) ids.insert(pair.first, pair.second);
    return {
        {"edits", write_edits(item.edits)}, {"match", write_match(item.match)},
        {"path", item.path}, {"downloaded", item.downloaded}, {"modified", item.modified},
        {"size", item.bytes}, {"stamp", item.fingerprint}, {"poster", item.poster_key},
        {"identified", item.identified}, {"title", item.info.title}, {"show", item.info.show_title},
        {"plot", item.info.plot}, {"ids", ids}, {"year", item.info.year.value_or(-1)},
        {"season", item.info.season.value_or(-1)}, {"episode", item.info.episode.value_or(-1)}
    };
}

Entry deserialize(const QJsonObject& obj)
{
    Entry item;
    item.edits = read_edits(obj.value("edits").toObject());
    item.match = read_match(obj.value("match").toObject());
    item.path = obj.value("path").toString();
    item.downloaded = obj.value("downloaded").toBool();
    item.identified = obj.value("identified").toBool();
    item.modified = obj.value("modified").toInteger();
    item.bytes = obj.value("size").toInteger();
    item.fingerprint = obj.value("stamp").toString();
    item.poster_key = obj.value("poster").toString();
    item.info.title = obj.value("title").toString().left(512);
    item.info.show_title = obj.value("show").toString().left(512);
    item.info.plot = obj.value("plot").toString().left(16384);
    if (const int year = obj.value("year").toInt(-1); year > 0) item.info.year = year;
    if (const int season = obj.value("season").toInt(-1); season >= 0) item.info.season = season;
    if (const int episode = obj.value("episode").toInt(-1); episode >= 0) item.info.episode = episode;
    const auto ids = obj.value("ids").toObject();
    for (auto it = ids.begin(); it != ids.end(); ++it)
        item.info.ids.emplace(it.key(), it.value().toString());
    return item;
}

bool load(const QString& file_name, std::map<QString, Entry>& files)
{
    QFile file(file_name);
    if (!file.exists()) return true;
    if (!file.open(QIODevice::ReadOnly) || file.size() > max_index_bytes) return false;
    const auto raw = file.read(max_index_bytes + 1);
    if (file.error() != QFile::NoError || raw.size() > max_index_bytes) return false;
    QJsonParseError error;
    const auto json = QJsonDocument::fromJson(raw, &error).object();
    if (error.error != QJsonParseError::NoError || json.value("schema").toInt() != schema
        || !json.value("files").isArray()) return false;
    const auto rows = json.value("files").toArray();
    if (rows.size() > max_entries) return false;
    for (const auto& row : rows) {
        auto file_entry = deserialize(row.toObject());
        if (!QDir::isAbsolutePath(file_entry.path) || !video_file(file_entry.path)) continue;
        const QString key = path_key(file_entry.path);
        files.emplace(key, std::move(file_entry));
    }
    return true;
}

bool save(const ScanRequest& request, const QString& path, const QList<Entry>& files)
{
    QJsonArray rows;
    for (const auto& item : files) {
        if (request.cancelled->load()) return false;
        rows.append(serialize(item));
    }
    const auto bytes = QJsonDocument(QJsonObject{{"schema", schema}, {"files", rows}})
                               .toJson(QJsonDocument::Compact);
    QSaveFile out(path);
    if (bytes.size() > max_index_bytes || !out.open(QIODevice::WriteOnly)) return false;
    out.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    return out.write(bytes) == bytes.size() && !request.cancelled->load() && out.commit();
}

QString art_path(const QString& storage, const QString& key)
{
    static const QRegularExpression valid(QStringLiteral("^[0-9a-f]{64}$"));
    const bool custom = key.startsWith("user:");
    const auto id = custom ? key.mid(5) : key;
    const auto dir = QDir(storage).filePath(custom ? "user-art" : "art");
    if (storage.isEmpty() || id.size() != 64 || !valid.match(id).hasMatch()
        || QFileInfo(dir).isSymLink()) return {};
    return QDir(dir).filePath(id + ".png");
}

QImage decode(QIODevice* input)
{
    QImageReader reader(input);
    const auto format = reader.format();
    if (format != "png" && format != "jpeg" && format != "webp") return {};
    const auto size = reader.size();
    if (!size.isValid() || size.isEmpty() || qint64(size.width()) * size.height() > max_art_pixels) return {};
    reader.setAutoTransform(true);
    if (size.width() > 360 || size.height() > 540)
        reader.setScaledSize(size.scaled(360, 540, Qt::KeepAspectRatio));
    return reader.read();
}

QImage read_image(const QString& path)
{
    if (path.isEmpty()) return {};
    const QFileInfo info(path);
    if (info.isSymLink() || !info.isFile() || info.size() > max_art_bytes) return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > max_art_bytes) return {};
    return decode(&file);
}

QString store_poster(const QString& storage, const QString& key, const QImage& image)
{
    const auto path = art_path(storage, key);
    if (image.isNull() || path.isEmpty() || QFileInfo(path).isSymLink()
        || !QDir().mkpath(QFileInfo(path).absolutePath())) return {};
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) return {};
    out.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    if (!image.save(&out, "PNG") || !out.commit()) return {};
    return key;
}

QString cache_poster(const QString& storage, const QFileInfo& poster)
{
    const QString signature = stamp(poster);
    if (signature.isEmpty()) return {};
    const auto key = digest(signature);
    const auto path = art_path(storage, key);
    if (path.isEmpty() || QFileInfo(path).isSymLink()) return {};
    if (QFileInfo(path).isFile()) return key;
    return store_poster(storage, key, read_image(poster.filePath()));
}

QString store_upload(const QString& storage, const QString& path)
{
    const auto image = read_image(path);
    if (image.isNull()) return {};
    const auto normalized = image.convertToFormat(QImage::Format_RGBA8888);
    const auto bytes = QByteArray::fromRawData(reinterpret_cast<const char*>(normalized.constBits()),
                                               normalized.sizeInBytes());
    const auto key = "user:" + digest(QString::number(image.width()) + 'x' + QString::number(image.height())
                      + QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()));
    return store_poster(storage, key, image);
}

QString store_download(const QString& storage, QByteArray bytes)
{
    if (bytes.isEmpty() || bytes.size() > max_art_bytes) return {};
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::ReadOnly)) return {};
    const auto key = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    return store_poster(storage, key, decode(&buffer));
}

void prune_art(const QString& storage, const QSet<QString>& keep, bool custom)
{
    const auto dir = QDir(storage).filePath(custom ? "user-art" : "art");
    const QFileInfo folder(dir);
    if (!folder.isDir() || folder.isSymLink()) return;
    QDirIterator it(dir, {"*.png"}, QDir::Files | QDir::NoSymLinks);
    while (it.hasNext()) {
        const auto path = it.next();
        auto key = it.fileInfo().completeBaseName();
        if (custom) key.prepend("user:");
        if (!keep.contains(key) && path == art_path(storage, key)) QFile::remove(path);
    }
}

// User-chosen photos are durable data. Clearing the thumbnail cache never
// touches them. Cleanup only targets our generated digest names after commit.
void maintain_art(const QString& storage, const QList<Entry>& files)
{
    constexpr qint64 limit = 256 * 1024 * 1024;
    qint64 retained = 0;
    QSet<QString> keep;
    for (const auto& item : files) {
        if (!item.edits.poster_key.isEmpty()) keep.insert(item.edits.poster_key);
        for (const auto& key : {item.poster_key, item.match.poster_key}) {
            if (key.isEmpty() || keep.contains(key)) continue;
            const auto path = art_path(storage, key);
            if (path.isEmpty()) continue;
            const QFileInfo art(path);
            if (art.isSymLink() || !art.isFile() || art.size() > limit - retained) continue;
            keep.insert(key);
            retained += art.size();
        }
    }
    prune_art(storage, keep, false);
    prune_art(storage, keep, true);
}

bool update_fields(Entry& item, const ScanRequest& request, const Change& change, QString& error)
{
    if (!change.fingerprint.isEmpty() && change.fingerprint != item.fingerprint) {
        error = QObject::tr("文件已变化，请重新打开详情");
        return false;
    }
    if (change.edits) {
        item.edits = *change.edits;
        if (!change.artwork_path.isEmpty()) {
            item.edits.poster_key = store_upload(request.storage, change.artwork_path);
            if (item.edits.poster_key.isEmpty()) {
                error = QObject::tr("海报无法读取，请选择较小的 PNG、JPEG 或 WebP 图片");
                return false;
            }
        }
    }
    if (change.match && !item.edits.locked && (change.match->manual || !item.match.manual)) {
        item.match = *change.match;
        if (!change.artwork_bytes.isEmpty())
            item.match.poster_key = store_download(request.storage, change.artwork_bytes);
    }
    return true;
}

QFileInfo find_art(const QString& base, const QString& folder, bool single)
{
    for (const auto& stem : {base + "-poster", base, single ? folder + "/poster" : QString{}}) {
        if (stem.isEmpty()) continue;
        for (const auto& ext : {".jpg", ".jpeg", ".png", ".webp"}) {
            const QFileInfo file(stem + ext);
            if (!file.isSymLink() && file.isFile()) return file;
        }
    }
    return {};
}

void infer_episode(Entry& item)
{
    static const QRegularExpression sequence(
        QStringLiteral(R"(^(.+?)[ ._-]+S([0-9]{1,3})E([0-9]{1,4})(?:[ ._-]|$))"),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = sequence.match(QFileInfo(item.path).completeBaseName());
    if (!match.hasMatch()) return;
    if (item.info.show_title.isEmpty()) item.info.show_title = match.captured(1).replace('.', ' ').simplified();
    if (!item.info.season) item.info.season = match.captured(2).toInt();
    if (!item.info.episode) item.info.episode = match.captured(3).toInt();
}

struct FolderInfo {
    bool single = false;
    QMultiHash<QString, QString> subtitles;

    void inspect(const QString& folder, const ScanRequest& request)
    {
        static const QSet<QString> types{"srt", "ass", "ssa", "vtt"};
        static const QRegularExpression tag(QStringLiteral("^(?:[A-Za-z]{2,3}(?:[-_][A-Za-z]{2,5})?|forced|default|CC)$"));
        QDirIterator it(folder, QDir::Files | QDir::NoSymLinks | QDir::Readable);
        int videos = 0;
        while (it.hasNext() && !request.cancelled->load()) {
            const auto path = it.next();
            if (video_file(path)) {
                ++videos;
                continue;
            }
            auto info = it.fileInfo();
            if (!types.contains(info.suffix().toLower()) || info.size() > 16 * 1024 * 1024
                || subtitles.size() >= 10000) continue;
            auto stem = info.completeBaseName();
            // Support Film.srt, Film.zh-Hans.srt and Film.en.forced.srt.
            // Do not allow a subtitle with a different directory or stem.
            for (int parts = 0; parts <= 2; ++parts) {
                subtitles.insert(path_key(stem), path);
                const auto dot = stem.lastIndexOf('.');
                if (dot <= 0 || !tag.match(stem.mid(dot + 1)).hasMatch()) break;
                stem.truncate(dot);
            }
        }
        single = videos == 1;
    }
};

bool refresh_file(Entry& item, const ScanRequest& request, bool single)
{
    const QFileInfo video(item.path);
    item.available = !video.isSymLink() && video.isFile() && video.isReadable();
    if (!request.local) {
        item.info = {};
        item.identified = false;
        item.poster_key.clear();
        item.fingerprint.clear();
    }
    if (!item.available) return false;
    item.bytes = video.size();
    item.modified = video.lastModified().toMSecsSinceEpoch();
    const auto folder = video.absolutePath();
    const auto base = folder + '/' + video.completeBaseName();
    QFileInfo nfo(base + ".nfo");
    if (request.local && single && !nfo.exists()) nfo.setFile(folder + "/movie.nfo");
    const auto poster = request.local && !request.clear_art ? find_art(base, folder, single) : QFileInfo{};
    const auto signature = digest(stamp(video) + '\n' + (request.local ? stamp(nfo) : QString{})
                                  + '\n' + stamp(poster));
    if (!request.refresh && item.fingerprint == signature
        && (item.poster_key.isEmpty() || QFile::exists(art_path(request.storage, item.poster_key)))) return false;
    item.fingerprint = signature;
    item.info = {};
    item.identified = false;
    item.poster_key.clear();
    if (request.local) {
        if (const auto meta = read_nfo_file(nfo.filePath())) {
            item.info = *meta;
            item.identified = true;
        }
        if (!poster.filePath().isEmpty()) item.poster_key = cache_poster(request.storage, poster);
        infer_episode(item);
    }
    return true;
}

bool under(const QString& path, const QStringList& roots)
{
    for (const auto& folder : roots)
        if (path.startsWith(folder)) return true;
    return false;
}

} // namespace

QString path_key(const QString& path)
{
    auto key = QDir::cleanPath(QDir::fromNativeSeparators(path));
#ifdef Q_OS_WIN
    key = key.toCaseFolded();
#endif
    return key;
}

QString Entry::title() const
{
    if (!info.show_title.isEmpty()) return info.show_title.simplified();
    if (!info.title.isEmpty()) return info.title.simplified();
    return QFileInfo(path).fileName();
}

QString Entry::caption() const
{
    QStringList fields;
    if (info.year) fields << QString::number(*info.year);
    if (info.season && info.episode)
        fields << QStringLiteral("S%1E%2").arg(*info.season, 2, 10, QLatin1Char('0'))
                     .arg(*info.episode, 2, 10, QLatin1Char('0'));
    if (!info.show_title.isEmpty() && !info.title.isEmpty()) fields << info.title.simplified();
    return fields.join(QStringLiteral(" · "));
}

QString Entry::group_key() const
{
    // Episode IDs are not show IDs. Group inferred episodes only within their library folder.
    if (!info.show_title.isEmpty()) {
        auto parent = QFileInfo(path).absoluteDir();
        static const QRegularExpression season_dir(QStringLiteral(R"(^(Season[ _-]*|S)\d+$)"),
                                                    QRegularExpression::CaseInsensitiveOption);
        if (season_dir.match(parent.dirName()).hasMatch()) parent = QDir(parent.absoluteFilePath(".."));
        return "tv:" + path_key(parent.absolutePath()) + '/' + info.show_title.simplified().toCaseFolded();
    }
    if (!edits.version_group.isEmpty()) return "version:" + edits.version_group.simplified().toCaseFolded();
    for (const auto& type : {QStringLiteral("tmdb"), QStringLiteral("imdb")}) {
        auto it = info.ids.find(type);
        if (it != info.ids.end() && !it->second.isEmpty()) return "movie:" + type + ':' + it->second;
    }
    return "file:" + path_key(path);
}

bool Entry::matches(const QString& text) const
{
    return text.isEmpty() || title().contains(text, Qt::CaseInsensitive)
           || caption().contains(text, Qt::CaseInsensitive)
           || edits.collection.contains(text, Qt::CaseInsensitive)
           || path.contains(text, Qt::CaseInsensitive);
}

QImage load_poster(const QString& storage, const QString& key)
{
    if (key.isEmpty()) return {};
    return read_image(art_path(storage, key));
}

ScanResult scan(const ScanRequest& request)
{
    ScanResult result;
    const auto cancelled = [&] {
        result.cancelled = request.cancelled->load();
        return result.cancelled;
    };
    if (cancelled()) return result;
    if (request.storage.isEmpty() || !QDir().mkpath(request.storage)) {
        result.error = QObject::tr("无法创建片库索引目录");
        return result;
    }
    QLockFile lock(QDir(request.storage).filePath("index.lock"));
    if (!lock.tryLock(500)) {
        result.error = QObject::tr("其他窗口正在更新片库，请稍后重试");
        return result;
    }
    const auto db = QDir(request.storage).filePath("index.json");
    std::map<QString, Entry> files;
    if (!load(db, files)) {
        result.error = QObject::tr("片库索引损坏或版本不兼容，已保留原文件");
        return result;
    }
    QStringList roots;
    for (const auto& path : request.roots) {
        if (!QDir::isAbsolutePath(path) || path.startsWith(':')) continue;
        auto root = path_key(path);
        if (!root.endsWith('/')) root += '/';
        if (!roots.contains(root)) roots.append(root);
    }
    for (auto it = files.begin(); it != files.end();) {
        if (!it->second.downloaded && !under(it->first, roots)) it = files.erase(it);
        else ++it;
    }

    QSet<QString> found;
    auto add = [&](const QString& path, bool downloaded) {
        if (path.isEmpty() || !QDir::isAbsolutePath(path) || path.startsWith(':') || !video_file(path)) return;
        const auto key = path_key(path);
        if (key.contains("/.falcon-trash/") || QFileInfo(path).isSymLink()) return;
        found.insert(key);
        auto [it, added] = files.try_emplace(key);
        auto& entry = it->second;
        entry.discovered |= added;
        entry.path = QDir::cleanPath(path);
        entry.downloaded |= downloaded;
    };
    for (const auto& path : request.completed) {
        if (cancelled()) return result;
        if (QFileInfo(path).isFile()) add(path, true);
        if (files.size() > max_entries) break;
    }
    for (const auto& path : request.roots) {
        if (cancelled()) return result;
        const QFileInfo folder(path);
        if (path.startsWith(':') || !folder.isAbsolute() || folder.isSymLink() || !folder.isDir() || !folder.isReadable()) {
            result.offline_roots.append(path);
            continue;
        }
        QDirIterator it(path, QDir::Files | QDir::NoSymLinks | QDir::Readable,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            if (cancelled()) return result;
            const auto file_path = it.next();
            add(file_path, false);
            if (files.size() > max_entries) break;
        }
        if (files.size() > max_entries) break;
    }
    if (files.size() > max_entries) {
        result.error = QObject::tr("文件数量超过单库上限，请减少扫描目录");
        return result;
    }

    std::map<QString, FolderInfo> folders;
    qint64 estimate = 0;
    for (auto& pair : files) {
        if (cancelled()) return result;
        auto& item = pair.second;
        bool one_video = false;
        // An inaccessible volume or a skipped symlink must not trigger a
        // second traversal via a stale path from the previous index.
        const bool visible = item.downloaded || found.contains(pair.first);
        if (request.local && visible && QFileInfo(item.path).isFile()) {
            const auto folder = QFileInfo(item.path).absolutePath();
            auto [it, fresh] = folders.try_emplace(folder);
            if (fresh) it->second.inspect(folder, request);
            if (cancelled()) return result;
            one_video = it->second.single;
            item.subtitles = it->second.subtitles.values(path_key(QFileInfo(item.path).completeBaseName()));
            std::sort(item.subtitles.begin(), item.subtitles.end());
        }
        if (!visible) {
            item.available = false;
            if (!request.local) {
                item.info = {};
                item.identified = false;
                item.fingerprint.clear();
                item.poster_key.clear();
            }
        } else if (refresh_file(item, request, one_video)) {
            ++result.updated;
        }
        if (request.clear_art) {
            item.poster_key.clear();
            item.match.poster_key.clear();
        }
        const auto change = request.changes.constFind(pair.first);
        if (change != request.changes.cend() && !update_fields(item, request, *change, result.error))
            return result;
        if (item.available) item.resume_seconds = saved_position(request.storage, item);
        estimate += item.edits.title.size() + item.edits.plot.size() + item.match.plot.size();
        estimate += item.info.plot.size() + item.path.size() + item.info.title.size();
        if (estimate > max_index_bytes) {
            result.error = QObject::tr("片库索引过大，请减少扫描目录");
            return result;
        }
        result.files.append(std::move(item));
    }
    std::sort(result.files.begin(), result.files.end(), [](const auto& a, const auto& b) {
        if (a.modified != b.modified) return a.modified > b.modified;
        return a.path < b.path;
    });
    if (cancelled()) return result;
    if (!save(request, db, result.files) && !cancelled()) {
        result.error = QObject::tr("未能保存片库索引，已保留旧版本");
        return result;
    }
    if (!cancelled()) {
        maintain_art(request.storage, result.files);
        for (auto& item : result.files) merge_metadata(item);
    }
    return result;
}
} // namespace falcon::desktop::media
