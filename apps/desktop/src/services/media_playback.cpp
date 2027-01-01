#include "services/media_playback.hpp"

#include <QCryptographicHash>
#include <QDirIterator>
#include <QFile>
#include <QRegularExpression>

#include <cmath>

namespace falcon::desktop::media {

QString progress_directory(const QString& storage, const Entry& item)
{
    if (storage.isEmpty() || !item.available || item.path.isEmpty()) return {};
    const auto id = path_key(item.path) + '\n' + QString::number(item.bytes) + '\n' + QString::number(item.modified);
    const auto digest = QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha256).toHex();
    const auto parent = QDir(storage).filePath("watch-later");
    const auto directory = QDir(parent).filePath(QString::fromLatin1(digest));
    if (QFileInfo(parent).isSymLink() || QFileInfo(directory).isSymLink()) return {};
    return directory;
}

int saved_position(const QString& storage, const Entry& item)
{
    const auto path = progress_directory(storage, item);
    if (path.isEmpty() || !QFileInfo(path).isDir()) return 0;
    QDirIterator it(path, QDir::Files | QDir::NoSymLinks | QDir::Readable);
    static const QRegularExpression key(QStringLiteral("^[0-9a-fA-F]{32}$"));
    static const QRegularExpression start(QStringLiteral(R"((?:^|\n)start=([0-9]+(?:\.[0-9]+)?)\r?(?:\n|$))"));
    // mpv also creates redirect entries for ancestor directories. They
    // contain no position. Only consume a simple numeric 'start' value.
    int limit = 64;
    while (it.hasNext() && limit-- > 0) {
        QFile file(it.next());
        if (!key.match(it.fileName()).hasMatch() || it.fileInfo().size() > 4096
            || !file.open(QIODevice::ReadOnly)) continue;
        const auto match = start.match(QString::fromLatin1(file.read(4096)));
        if (!match.hasMatch()) continue;
        bool ok = false;
        const auto seconds = match.captured(1).toDouble(&ok);
        if (ok && std::isfinite(seconds) && seconds >= 1 && seconds <= 604800)
            return static_cast<int>(seconds);
    }
    return 0;
}

QStringList playback_arguments(const Entry& item, const QString& subtitle, const QString& directory)
{
    QStringList args;
    if (!directory.isEmpty()) {
        args << ("--watch-later-dir=" + QDir::toNativeSeparators(directory))
             << "--watch-later-options=start" << "--save-position-on-quit=yes"
             << "--resume-playback=yes" << "--write-filename-in-watch-later-config=no";
    }
    if (!subtitle.isEmpty() && item.subtitles.contains(subtitle)) {
        const QFileInfo sidecar(subtitle);
        if (!sidecar.isSymLink() && sidecar.isFile() && sidecar.isReadable())
            args << "--sub-auto=no" << ("--sub-file=" + QDir::toNativeSeparators(subtitle));
    }
    args << "--" << QDir::toNativeSeparators(item.path);
    return args;
}

QString position_label(int seconds)
{
    const auto mmss = QStringLiteral("%1:%2")
        .arg(seconds / 60 % 60, 2, 10, QLatin1Char('0')).arg(seconds % 60, 2, 10, QLatin1Char('0'));
    return seconds < 3600 ? mmss : QString::number(seconds / 3600) + ':' + mmss;
}
} // namespace falcon::desktop::media
