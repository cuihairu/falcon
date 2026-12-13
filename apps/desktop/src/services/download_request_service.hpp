#pragma once

#include <falcon/download_options.hpp>

#include <QString>

#include <cstddef>
#include <string>

namespace falcon::desktop {

class DownloadService;

struct DownloadRequestDefaults {
    std::size_t max_connections = 1;
    std::string output_directory;
    std::size_t speed_limit = 0;
    std::size_t timeout_seconds = 0;
    std::size_t max_retries = 0;
};

/// Builds the standard desktop download options and queues the request.
class DownloadRequestService final {
public:
    static falcon::DownloadOptions build_options(
        const DownloadRequestDefaults& defaults,
        const QString& output_directory_override = {},
        bool auto_rename = false);
    static void submit(DownloadService& downloads, const QString& url,
                       bool start_immediately,
                       const DownloadRequestDefaults& defaults,
                       const QString& output_directory_override = {},
                       bool auto_rename = false);
};

} // namespace falcon::desktop
