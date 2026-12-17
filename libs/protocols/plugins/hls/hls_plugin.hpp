/**
 * @file hls_plugin.hpp
 * @brief HLS (HTTP Live Streaming) 协议处理器
 * @author Falcon Team
 * @date 2025-12-21
 */

#pragma once

#include <falcon/protocol_handler.hpp>
#include "hls_transfer_session.hpp"
#include <string>
#include <memory>
#include <vector>

namespace falcon {

// Forward declaration
namespace protocols {

/**
 * @class HLSHandler
 * @brief HLS 和 DASH 流媒体协议处理器
 *
 * HLS playlist 与媒体段由原生 TransferSession 执行。
 */
class HLSHandler final : public IProtocolHandler, public ITransferSessionProvider {
public:
    /**
     * @brief 构造函数
     */
    explicit HLSHandler(HlsTransferSession::ResourceFetcher fetcher = {});

    /**
     * @brief 析构函数
     */
    ~HLSHandler() override;

    // Non-copyable
    HLSHandler(const HLSHandler&) = delete;
    HLSHandler& operator=(const HLSHandler&) = delete;

    // IProtocolHandler 接口实现
    [[nodiscard]] std::string protocol_name() const override { return "hls"; }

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

    [[nodiscard]] int priority() const override { return 45; }

private:
    HlsTransferSession::ResourceFetcher fetcher_;
};

/// Factory function to create HLS handler
std::unique_ptr<IProtocolHandler> create_hls_handler();

} // namespace protocols
} // namespace falcon
