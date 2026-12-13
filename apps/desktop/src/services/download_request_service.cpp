#include "download_request_service.hpp"

#include "download_service.hpp"

namespace falcon::desktop {

void DownloadRequestService::submit(
    DownloadService& downloads, const QString& url, bool start_immediately,
    const DownloadRequestDefaults& defaults,
    const QString& output_directory_override, bool auto_rename) {
    downloads.add_task(url, build_options(defaults, output_directory_override,
                                          auto_rename),
                       start_immediately);
}

} // namespace falcon::desktop
