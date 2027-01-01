#pragma once

#include <QByteArray>
#include <QString>

#include <map>
#include <optional>

namespace falcon::desktop::media {

struct NfoMetadata {
    QString title;
    QString plot;
    QString show_title;
    std::map<QString, QString> ids;
    std::optional<int> year = std::nullopt;
    std::optional<int> season = std::nullopt;
    std::optional<int> episode = std::nullopt;
};

// Only the Kodi/Jellyfin XML subset. No resolving external references or URLs.
inline constexpr int max_nfo_bytes = 1024 * 1024;
std::optional<NfoMetadata> parse_nfo(const QByteArray& xml);
std::optional<NfoMetadata> read_nfo_file(const QString& file_name);
std::optional<NfoMetadata> read_sidecar(const QString& video_path);

} // namespace falcon::desktop::media
