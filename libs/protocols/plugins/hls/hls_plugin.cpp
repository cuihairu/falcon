#include "hls_plugin.hpp"

#include <falcon/logger.hpp>

#include <stdexcept>
#include <utility>

namespace falcon::protocols {

HLSHandler::HLSHandler(HlsTransferSession::ResourceFetcher fetcher)
    : fetcher_(std::move(fetcher)) {
    FALCON_LOG_INFO("HLS handler initialized");
}

HLSHandler::~HLSHandler() = default;

std::vector<std::string> HLSHandler::supported_schemes() const {
    return {"http", "https"};
}

bool HLSHandler::can_handle(const std::string& url) const {
    return url.find(".m3u8") != std::string::npos ||
           url.find("m3u8") != std::string::npos;
}

FileInfo HLSHandler::get_file_info(const std::string& url,
                                   const DownloadOptions&) {
    FileInfo info;
    info.url = url;
    info.supports_resume = supports_resume();
    info.filename = "stream";
    info.total_size = 0;
    return info;
}

void HLSHandler::download(DownloadTask::Ptr, IEventListener*) {
    throw std::logic_error("HLS transfers must run through TransferSession");
}

void HLSHandler::pause(DownloadTask::Ptr) {}
void HLSHandler::resume(DownloadTask::Ptr, IEventListener*) {}
void HLSHandler::cancel(DownloadTask::Ptr) {}

std::unique_ptr<TransferSession> HLSHandler::create_session(
    const TransferSessionParameters& parameters) {
    return std::make_unique<HlsTransferSession>(parameters, fetcher_);
}

std::unique_ptr<IProtocolHandler> create_hls_handler() {
    return std::make_unique<HLSHandler>();
}

}  // namespace falcon::protocols
