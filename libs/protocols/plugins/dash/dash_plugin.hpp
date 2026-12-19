#pragma once

#include <falcon/protocol_handler.hpp>

#include "dash_transfer_session.hpp"

#include <memory>
#include <string>
#include <vector>

namespace falcon::protocols {

class DashHandler final : public IProtocolHandler, public ITransferSessionProvider {
public:
    explicit DashHandler(DashTransferSession::ResourceFetcher fetcher = {});
    ~DashHandler() override;

    DashHandler(const DashHandler&) = delete;
    DashHandler& operator=(const DashHandler&) = delete;

    [[nodiscard]] std::string protocol_name() const override { return "dash"; }
    [[nodiscard]] std::vector<std::string> supported_schemes() const override;
    [[nodiscard]] bool can_handle(const std::string& url) const override;
    [[nodiscard]] FileInfo get_file_info(const std::string& url,
                                         const DownloadOptions& options) override;
    void download(DownloadTask::Ptr task, IEventListener* listener) override;
    void pause(DownloadTask::Ptr task) override;
    void resume(DownloadTask::Ptr task, IEventListener* listener) override;
    void cancel(DownloadTask::Ptr task) override;
    [[nodiscard]] std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override;
    [[nodiscard]] bool supports_resume() const override { return false; }
    [[nodiscard]] bool supports_segments() const override { return true; }
    [[nodiscard]] int priority() const override { return 46; }

private:
    DashTransferSession::ResourceFetcher fetcher_;
};

std::unique_ptr<IProtocolHandler> create_dash_handler();

}  // namespace falcon::protocols
