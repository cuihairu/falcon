#include "dash_plugin.hpp"

#include <falcon/logger.hpp>

#include <stdexcept>
#include <utility>

namespace falcon::protocols {

DashHandler::DashHandler(DashTransferSession::ResourceFetcher fetcher)
    : fetcher_(std::move(fetcher)) {
    FALCON_LOG_INFO("DASH handler initialized");
}

DashHandler::~DashHandler() = default;

std::vector<std::string> DashHandler::supported_schemes() const {
    return {"http", "https"};
}

bool DashHandler::can_handle(const std::string& url) const {
    return url.find(".mpd") != std::string::npos;
}

FileInfo DashHandler::get_file_info(const std::string& url,
                                    const DownloadOptions&) {
    FileInfo info;
    info.url = url;
    info.supports_resume = supports_resume();
    info.filename = "stream.mp4";
    info.total_size = 0;
    return info;
}

void DashHandler::download(DownloadTask::Ptr, IEventListener*) {
    throw std::logic_error("DASH transfers must run through TransferSession");
}

void DashHandler::pause(DownloadTask::Ptr) {}
void DashHandler::resume(DownloadTask::Ptr, IEventListener*) {}
void DashHandler::cancel(DownloadTask::Ptr) {}

std::unique_ptr<TransferSession> DashHandler::create_session(
    const TransferSessionParameters& parameters) {
    return std::make_unique<DashTransferSession>(parameters, fetcher_);
}

std::unique_ptr<IProtocolHandler> create_dash_handler() {
    return std::make_unique<DashHandler>();
}

}  // namespace falcon::protocols
