/**
 * @file qqdl_plugin.hpp
 * @brief QQ旋风 QQDL 协议插件
 * @author Falcon Team
 * @date 2025-12-21
 */

#pragma once

#include <falcon/protocol_handler.hpp>
#include <falcon/protocol_handler_extension.hpp>
#include <string>
#include <vector>
#include <memory>
#include <mutex>
#include <atomic>

namespace falcon {

// Forward declaration
class ProtocolRegistry;

namespace protocols {

/**
 * @class QQDLHandler
 * @brief QQ旋风 QQDL 协议处理器
 *
 * 支持 qqlink:// 格式的链接解析和下载
 * QQ旋风链接是对原始 URL 经过特定编码和加密后的结果
 */
class QQDLHandler : public IProtocolHandler, public IProtocolHandlerExtension,
                    public ITransferSessionProvider {
public:
    /**
     * @brief 构造函数
     */
    QQDLHandler();

    /**
     * @brief 析构函数
     */
    ~QQDLHandler() override;

    // Non-copyable
    QQDLHandler(const QQDLHandler&) = delete;
    QQDLHandler& operator=(const QQDLHandler&) = delete;

    // IProtocolHandler 接口实现
    [[nodiscard]] std::string protocol_name() const override { return "qqdl"; }

    [[nodiscard]] std::vector<std::string> supported_schemes() const override;

    [[nodiscard]] bool can_handle(const std::string& url) const override;

    [[nodiscard]] FileInfo get_file_info(const std::string& url,
                                         const DownloadOptions& options) override;

    /// DLC-104c: legacy shadow task branch removed; production execution only via native create_session delegation.
    void download(DownloadTask::Ptr task, IEventListener* listener) override;
    [[nodiscard]] std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override;

    void pause(DownloadTask::Ptr task) override;

    void resume(DownloadTask::Ptr task, IEventListener* listener) override;

    void cancel(DownloadTask::Ptr task) override;

    [[nodiscard]] bool supports_resume() const override { return true; }

    [[nodiscard]] int priority() const override { return 35; }

    // IProtocolHandlerExtension 接口实现
    void set_protocol_registry(ProtocolRegistry* registry) override {
        registry_ = registry;
    }

private:
    /**
     * @brief 解析QQ旋风链接
     */
    std::string parseQQUrl(const std::string& qqUrl);

    /**
     * @brief 解码QQ旋风链接
     */
    std::string decodeQQUrl(const std::string& encoded);

    /**
     * @brief Base64 解码
     */
    static std::string base64_decode(const std::string& encoded);

    // ProtocolRegistry used for native session delegation
    ProtocolRegistry* registry_ = nullptr;
};

/// Factory function to create QQDL handler
std::unique_ptr<IProtocolHandler> create_qqdl_handler();

} // namespace protocols
} // namespace falcon
