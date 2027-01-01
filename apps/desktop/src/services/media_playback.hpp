#pragma once

#include "services/media_index.hpp"

namespace falcon::desktop::media {

// Per-file mpv state is independent of download rows and NFO changes.
QString progress_directory(const QString& storage, const Entry& item);
int saved_position(const QString& storage, const Entry& item);
QStringList playback_arguments(const Entry& item, const QString& subtitle, const QString& directory);
QString position_label(int seconds);

} // namespace falcon::desktop::media
