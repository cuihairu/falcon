#include "download_request_service.hpp"

namespace falcon::desktop {

falcon::DownloadOptions DownloadRequestService::build_options(
    const DownloadRequestDefaults& defaults,
    const QString& output_directory_override, bool auto_rename) {
    falcon::DownloadOptions options;
    // Negative is the desktop backend's sentinel for global seed defaults.
    options.seed_ratio = -1.0;
    options.max_connections = defaults.max_connections;
    options.output_directory = defaults.output_directory;
    options.speed_limit = defaults.speed_limit;
    options.timeout_seconds = defaults.timeout_seconds;
    options.max_retries = defaults.max_retries;
    if (!output_directory_override.isEmpty()) {
        options.output_directory = output_directory_override.toStdString();
    }
    options.auto_file_renaming = auto_rename;
    return options;
}

} // namespace falcon::desktop
