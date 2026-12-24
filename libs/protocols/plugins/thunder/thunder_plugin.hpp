/**
 * @file thunder_plugin.hpp
 * @brief 迅雷 Thunder 协议插件
 * @author Falcon Team
 * @date 2025-12-21
 */

#pragma once

#include <falcon/protocol_handler.hpp>
#include <falcon/protocol_handler_extension.hpp>
#include <string>
#include <vector>
#include <memory>
#include <map>
#include <thread>
#include <mutex>
#include <atomic>

namespace falcon {

// Forward declaration
class ProtocolRegistry;

namespace protocols {

/**
 * @class ThunderHandler
 * @brief 迅雷 Thunder 协议处理器
 *
 * 支持 thunder:// 和 thunderxl:// 格式的链接解析和下载
 * 迅雷链接是对原始 URL 经过 Base64 编码和特定算法处理后的结果
 */
class ThunderHandler : public IProtocolHandler, public IProtocolHandlerExtension,
                       public ITransferSessionProvider {
public:
    /**
     * @brief 构造函数
     */
    ThunderHandler();

    /**
     * @brief 析构函数
     */
    ~ThunderHandler() override;

    // Non-copyable
    ThunderHandler(const ThunderHandler&) = delete;
    ThunderHandler& operator=(const ThunderHandler&) = delete;

    // IProtocolHandler 接口实现
    [[nodiscard]] std::string protocol_name() const override { return "thunder"; }

    [[nodiscard]] std::vector<std::string> supported_schemes() const override;

    [[nodiscard]] bool can_handle(const std::string& url) const override;

    [[nodiscard]] FileInfo get_file_info(const std::string& url,
                                         const DownloadOptions& options) override;

    /// DLC-104b：旧影子任务执行分支已删除；生产执行只经 create_session
    /// 原生委托。残留的旧入口调用立即显式失败，绝不创建影子任务。
    void download(DownloadTask::Ptr task, IEventListener* listener) override;
    [[nodiscard]] std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override;

    void pause(DownloadTask::Ptr task) override;

    void resume(DownloadTask::Ptr task, IEventListener* listener) override;

    void cancel(DownloadTask::Ptr task) override;

    [[nodiscard]] bool supports_resume() const override { return true; }

    [[nodiscard]] int priority() const override { return 40; }

    // IProtocolHandlerExtension 接口实现
    void set_protocol_registry(ProtocolRegistry* registry) override {
        registry_ = registry;
    }

private:
    /**
     * @brief 解析迅雷链接
     */
    std::string parseThunderUrl(const std::string& thunderUrl);

    /**
     * @brief 解码经典迅雷链接（thunder://）
     */
    std::string decodeClassicThunder(const std::string& encoded);

    /**
     * @brief 解码迅雷离线链接（thunderxl://）
     */
    std::string decodeThunderXL(const std::string& encoded);

    /**
     * @brief 验证解析后的 URL
     */
    bool isValidUrl(const std::string& url);

    /**
     * @brief Base64解码
     */
    std::string base64_decode(const std::string& encoded);

    // ProtocolRegistry 用于原生会话委托
    ProtocolRegistry* registry_ = nullptr;
};

/// Factory function to create Thunder handler
std::unique_ptr<IProtocolHandler> create_thunder_handler();

} // namespace protocols
} // namespace falcon
