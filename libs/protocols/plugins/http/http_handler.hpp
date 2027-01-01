#pragma once

#include <falcon/protocol_handler.hpp>
#include <falcon/source_refresh.hpp>

#include <memory>

namespace falcon {
namespace protocols {

/// HTTP/HTTPS protocol handler using libcurl
class HttpHandler : public IProtocolHandler, public ITransferSessionProvider,
                    public ISourceRefreshProvider {
public:
    HttpHandler();
    RefreshPlan validate_replacement(
        const std::string& previous_url, const std::string& replacement_url,
        const std::string& output_path, const DownloadOptions& sanitized_options,
        const std::string& confirmed_sha256, const std::string& previous_scope) override;
    ~HttpHandler() override;

    // Non-copyable
    HttpHandler(const HttpHandler&) = delete;
    HttpHandler& operator=(const HttpHandler&) = delete;

    [[nodiscard]] std::string protocol_name() const override { return "http"; }

    [[nodiscard]] std::vector<std::string> supported_schemes() const override {
        return {"http", "https"};
    }

    [[nodiscard]] bool can_handle(const std::string& url) const override;

    [[nodiscard]] FileInfo get_file_info(const std::string& url,
                                          const DownloadOptions& options) override;

    // DLC-102c：HTTP 旧执行体（Impl::download/download_single/
    // download_segmented 及 pause/resume/cancel 转发）已移除——执行与
    // 控制全部经 ITransferSessionProvider::create_session 原生会话。
    // 这四个覆盖仅为满足 IProtocolHandler 旧虚表（生产已无调用方：
    // metalink/wrapper 均经 provider 委托），接口层清理由 DLC-104k 承接；
    // 任何残留调用立即显式失败，绝不静默走旧路径。
    void download(DownloadTask::Ptr task, IEventListener* listener) override;
    void pause(DownloadTask::Ptr task) override;
    void resume(DownloadTask::Ptr task, IEventListener* listener) override;
    void cancel(DownloadTask::Ptr task) override;

    [[nodiscard]] std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override;

    [[nodiscard]] bool supports_resume() const override { return true; }


    [[nodiscard]] int priority() const override { return 100; }

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

/// Factory function to create HTTP handler
std::unique_ptr<IProtocolHandler> create_http_handler();

}  // namespace protocols
}  // namespace falcon
