/**
 * @file ed2k_plugin.hpp
 * @brief ED2K (eDonkey2000) 协议插件
 * @author Falcon Team
 * @date 2025-12-21
 */

#pragma once

#include <falcon/protocol_handler.hpp>
#include <falcon/protocol_handler_extension.hpp>
#include <string>
#include <vector>
#include <memory>
#include <array>
#include <map>
#include <thread>
#include <mutex>
#include <atomic>
#include <condition_variable>

namespace falcon {

// Forward declaration
class ProtocolRegistry;

namespace protocols {

//==============================================================================
// ED2K 文件链接官方格式解析（字段语义对齐 aMule ED2KLink.cpp / eMule
// CED2KFileLink；见 Wikipedia「ed2k URI scheme」与两实现源码）
//==============================================================================

/**
 * @brief 单个显式 peer 源
 *
 * 来自 |sources,addr:port[:cryptoptions[:sourcehash]],...|/（eMule/aMule
 * 正式形态，逗号分隔多项）或 |s=addr:port|（单源扩展形态）。
 */
struct ED2KLinkSource {
    std::string address;        ///< 主机名或 IPv4 点分地址（非空）
    uint16_t port = 0;          ///< 1..65535
    std::string crypt_options;  ///< 可选第三段，原样保留（aMule 语义：数字，
                                ///< 0x80 位 = 该源已具备协议混淆能力）
    std::string source_hash;    ///< cryptoptions 含 0x80 位时必须非空
};

/**
 * @brief ed2k://|file| 链接解析结果
 */
struct ED2KFileLink {
    std::string filename;                 ///< 文件名（percent-decode 后）
    uint64_t file_size = 0;               ///< 字节数，必须 > 0
    std::array<uint8_t, 16> hash{};       ///< eD2K 文件 MD4（32 位十六进制）
    std::vector<ED2KLinkSource> sources;  ///< 显式 peer 源
    std::vector<std::string> web_sources; ///< 网页源（|s=http(s)://…| 扩展形态，
                                          ///< 原样 URL）
    std::vector<std::array<uint8_t, 16>> block_hashes; ///< 分块哈希
                                           ///<（|p=hex:hex:…|，每段 32 位
                                           ///< 十六进制 MD4 解码为 16 字节，
                                           ///< 每 9500KiB 块一个；首段按
                                           ///< aMule 惯例为文件哈希本身）
    std::string aich_master_hash;          ///< AICH 主哈希（|h=BASE32|，20 字节
                                           ///< → 32 字符 base32）
};

/**
 * @brief 解析 ed2k 文件链接
 *
 * 接受官方竖线起步形态 ed2k://|file|name|size|hash|/（eMule/aMule 唯一
 * 接受的形态），并兼容本项目历史上的无竖线形态 ed2k://file|name|size|
 * hash|/。可选字段按官方语义分类：sources,（显式 peer）、s=（单源：peer
 * 或 http(s) 网页源）、p=（分块哈希）、h=（AICH 主哈希）；末段必须为
 * `/`；未知字段、空段、非法端口、非法哈希一律抛 InvalidURLException，
 * 消息含具体原因。
 *
 * @param url ed2k:// 链接原文
 * @return 解析结果
 * @throws InvalidURLException 格式非法
 * @throws UnsupportedProtocolException 非文件类链接（server/serverlist）
 */
ED2KFileLink parse_ed2k_file_link(const std::string& url);

/**
 * @class ED2KHandler
 * @brief ED2K (eDonkey2000) 协议处理器
 *
 * 支持 ed2k:// 格式的链接解析和下载
 * ED2K 是 eDonkey2000 网络使用的协议，也被称为电驴协议
 */
class ED2KHandler : public IProtocolHandler, public IProtocolHandlerExtension,
                    public ITransferSessionProvider {
public:
    /**
     * @brief 构造函数
     */
    ED2KHandler();

    /**
     * @brief 析构函数
     */
    ~ED2KHandler() override;

    // Non-copyable
    ED2KHandler(const ED2KHandler&) = delete;
    ED2KHandler& operator=(const ED2KHandler&) = delete;

    // IProtocolHandler 接口实现
    [[nodiscard]] std::string protocol_name() const override { return "ed2k"; }

    [[nodiscard]] std::vector<std::string> supported_schemes() const override;

    [[nodiscard]] bool can_handle(const std::string& url) const override;

    [[nodiscard]] FileInfo get_file_info(const std::string& url,
                                         const DownloadOptions& options) override;

    void download(DownloadTask::Ptr task, IEventListener* listener) override;
    [[nodiscard]] std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override;

    void pause(DownloadTask::Ptr task) override;

    void resume(DownloadTask::Ptr task, IEventListener* listener) override;

    void cancel(DownloadTask::Ptr task) override;

    [[nodiscard]] bool supports_resume() const override { return true; }

    [[nodiscard]] int priority() const override { return 30; }

    // IProtocolHandlerExtension 接口实现
    void set_protocol_registry(ProtocolRegistry* registry) override {
        std::lock_guard<std::mutex> lock(registryMutex_);
        registry_ = registry;
    }

private:
    /**
     * @brief ED2K文件信息结构
     */
    struct ED2KFileInfo {
        std::string filename;     // 文件名
        uint64_t filesize = 0;    // 文件大小（字节）
        std::array<uint8_t, 16> hash{};  // MD4哈希
        std::vector<std::string> sources;  // 显式 peer 源（addr:port）
        std::vector<std::string> web_sources;  // 网页源 URL（s=http(s)://…）
        std::vector<std::string> block_hashes;  // 分块哈希（p= 各段十六进制）
        std::string aich;         // AICH 主哈希（h=，32 字符 base32）
    };

    /**
     * @brief 任务上下文
     */
    struct TaskContext {
        DownloadTask::Ptr task;
        IEventListener* listener = nullptr;
        ED2KFileInfo fileInfo;
        std::atomic<bool> running{false};
        std::atomic<bool> paused{false};
        std::atomic<bool> cancelled{false};
        std::thread downloadThread;
        std::mutex mutex;
        uint64_t downloadedBytes = 0;
        /// 会话收口面（done 由 tasksMutex_ 保护）：工作线程收口时置位并
        /// 把自身线程对象 move 出 ctx 后自脱钩，控制面（cancel/析构）等
        /// done 而不是 join——ctx 的最后一个引用就在工作线程的 lambda
        /// 里，线程对象随 ctx 在工作线程内析构：join 会在工作线程仍
        /// joinable 时析构它（terminate）；控制面持锁 join 又与工作线程
        /// 取锁收口互等（死锁）
        std::condition_variable done_cv;
        bool done = false;
        /// 网页源委托的影子任务面（shadowMutex 保护）：同 id 同落盘路径的
        /// 替身 + 内层处理器指针，pause/resume/cancel 转发到内层数据流
        /// （加锁序：tasksMutex_ → shadowMutex，与 thunder/metalink 一致）
        std::mutex shadowMutex;
        std::shared_ptr<DownloadTask> shadow;
        IProtocolHandler* target = nullptr;
    };

    /**
     * @brief 解析ED2K链接
     */
    ED2KFileInfo parseED2KUrl(const std::string& ed2kUrl);

    /**
     * @brief 解析文件链接（官方格式解析结果 → 处理器内部信息）
     */
    ED2KFileInfo parseFileLink(const ED2KFileLink& link);

    /**
     * @brief 解析服务器链接
     */
    struct ServerInfo {
        std::string host;
        uint16_t port = 0;
        std::string name;
    };
    ServerInfo parseServerLink(const std::vector<std::string>& params);

    /**
     * @brief URL解码
     */
    std::string urlDecode(const std::string& encoded);

    /**
     * @brief 哈希转字符串
     */
    std::string hashToString(const std::array<uint8_t, 16>& hash);

    /**
     * @brief 下载线程主函数
     */
    void downloadThreadMain(std::shared_ptr<TaskContext> ctx);

    /**
     * @brief 尝试从源地址下载（委托给 HTTP）
     */
    void downloadFromSources(std::shared_ptr<TaskContext> ctx);

    /**
     * @brief 网页源下载（|s=http(s)://…| 链接字段，ED2K-006）
     *
     * 经 ProtocolRegistry 把 URL 委托给对应处理器（影子任务：同 id 同
     * 落盘路径，仅 URL 换成网页源），完成后按「字节数 + 文件 MD4」校验
     * 内容一致性；多源逐个尝试，全败置 Failed。显式 peer 源不受影响，
     * 仍只走 eD2K peer 传输。
     */
    void downloadFromWebSources(std::shared_ptr<TaskContext> ctx);

    // 活动任务管理
    std::map<TaskId, std::shared_ptr<TaskContext>> activeTasks_;
    std::mutex tasksMutex_;

    // ProtocolRegistry 用于委托下载
    ProtocolRegistry* registry_ = nullptr;
    std::mutex registryMutex_;
};

/// Factory function to create ED2K handler
std::unique_ptr<IProtocolHandler> create_ed2k_handler();

} // namespace protocols
} // namespace falcon
