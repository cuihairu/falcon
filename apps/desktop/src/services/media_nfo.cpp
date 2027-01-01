#include "services/media_nfo.hpp"

#include <QFile>
#include <QFileInfo>
#include <QXmlStreamReader>

namespace falcon::desktop::media {
namespace {
std::optional<int> number(const QString& value, int minimum, int maximum)
{
    bool ok = false;
    const int n = value.toInt(&ok);
    if (ok && n >= minimum && n <= maximum) return n;
    return std::nullopt;
}
} // namespace

std::optional<NfoMetadata> parse_nfo(const QByteArray& xml)
{
    if (xml.isEmpty() || xml.size() > max_nfo_bytes) return std::nullopt;
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        const auto token = reader.readNext();
        if (token == QXmlStreamReader::DTD) return std::nullopt;
        if (reader.isStartElement()) break;
    }
    const bool episode = reader.name() == QLatin1String("episodedetails");
    if (!episode && reader.name() != QLatin1String("movie")) return std::nullopt;

    NfoMetadata data;
    while (reader.readNextStartElement()) {
        const auto tag = reader.name().toString();
        if (tag == QLatin1String("title")) {
            data.title = reader.readElementText().trimmed();
        } else if (tag == QLatin1String("plot")) {
            data.plot = reader.readElementText().trimmed().left(16384);
        } else if (tag == QLatin1String("year")) {
            data.year = number(reader.readElementText(), 1000, 9999);
        } else if (episode && tag == QLatin1String("showtitle")) {
            data.show_title = reader.readElementText().trimmed();
        } else if (episode && tag == QLatin1String("season")) {
            data.season = number(reader.readElementText(), 0, 9999);
        } else if (episode && tag == QLatin1String("episode")) {
            data.episode = number(reader.readElementText(), 0, 99999);
        } else if (tag == QLatin1String("uniqueid")) {
            const auto provider = reader.attributes().value("type").toString().trimmed().toLower();
            const auto id = reader.readElementText().trimmed();
            if (!provider.isEmpty() && provider.size() <= 64 && !id.isEmpty()
                && id.size() <= 256 && data.ids.size() < 64) {
                data.ids.insert_or_assign(provider, id);
            }
        } else {
            reader.skipCurrentElement();
        }
    }
    // Reject a second root or trailing malformed content before exposing any fields.
    while (!reader.atEnd()) reader.readNext();
    if (reader.hasError() || data.title.isEmpty() || data.title.size() > 512
        || data.show_title.size() > 512) return std::nullopt;
    return data;
}

std::optional<NfoMetadata> read_sidecar(const QString& video_path)
{
    const QFileInfo video(video_path);
    if (!video.isAbsolute() || !video.isFile()) return std::nullopt;
    return read_nfo_file(video.absolutePath() + '/' + video.completeBaseName() + ".nfo");
}

std::optional<NfoMetadata> read_nfo_file(const QString& file_name)
{
    const QFileInfo info(file_name);
    if (!info.isAbsolute() || info.suffix().compare("nfo", Qt::CaseInsensitive) != 0)
        return std::nullopt;
    if (info.isSymLink() || !info.isFile() || info.size() > max_nfo_bytes) return std::nullopt;
    QFile file(info.absoluteFilePath());
    if (!file.open(QIODevice::ReadOnly)) return std::nullopt;
    const auto bytes = file.read(max_nfo_bytes + 1);
    if (file.error() != QFile::NoError || !file.atEnd()) return std::nullopt;
    return parse_nfo(bytes);
}
} // namespace falcon::desktop::media
