/**
 * @file metalink_handler.hpp
 * @brief Metalink(.meta4/.metalink,RFC 5854)协议处理器
 *
 * 原生会话委托模型：远程清单经 HTTP 子会话获取；每个镜像经目标协议的
 * 原生 TransferSession 子会话下载到临时 part 路径，整文件大小与哈希校验
 * 通过后才经 OutputCommitter 发布并只上报一次 Completed。不创建影子
 * DownloadTask，不调用旧 handler->download 虚表。
 */
#pragma once

#include <falcon/protocol_handler.hpp>
#include <falcon/protocol_handler_extension.hpp>
#include <falcon/protocols/file_hash.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace falcon {

// Forward declaration
class ProtocolRegistry;

namespace protocols::metalink {

/// 优先级占位:RFC 5854 缺省 priority 视为最低
constexpr int kNoPriority = 2147483647;

/**
 * @struct MetalinkUrl
 * @brief 单个镜像 URL 及其排序属性
 */
struct MetalinkUrl {
    std::string url;
    std::string type;      ///< type 属性(http/ftp/bittorrent/...)
    std::string location;  ///< 地理位置 提示(仅记录,阶段1 不参与排序)
    int priority = kNoPriority;   ///< meta4:数值越小越优先
    int preference = -1;          ///< metalink3:数值越大越优先
};

/**
 * @struct MetalinkFile
 * @brief metalink 文档中一个 <file> 条目
 */
struct MetalinkFile {
    std::string name;              ///< 最终文件名(已拒绝路径穿越)
    std::uint64_t size = 0;        ///< 预期字节数(0 = 未知)
    /// 整文件哈希 {期望值(原样大小写), 算法};未知 type 已跳过
    std::vector<std::pair<std::string, HashAlgorithm>> hashes;
    std::vector<MetalinkUrl> urls; ///< 已按优先级排序的镜像列表
    // <pieces> 分片哈希阶段1 忽略(委托模式下整文件校验已足够)
};

/**
 * @class MetalinkFileParser
 * @brief metalink XML 文档 → MetalinkFile 列表
 *
 * 同时兼容 RFC 5854(.meta4,priority 升序)与 Metalink3
 * (.metalink,preference 降序)。语义解析交给 libmetalink(expat
 * 预检 + metalink_parse_memory,aria2 同款库)。解析失败(非法
 * XML/根元素不是 metalink/无 file/name 缺失或路径穿越/无可用镜像)
 * 抛 std::runtime_error(格式错误为 XmlParseError 子类,带行列号)。
 */
class MetalinkFileParser {
public:
    /// 解析文档,返回全部 file 条目(通常 1 个)
    static std::vector<MetalinkFile> parse(const std::string& xml_text);

    /// metalink hash type 属性值 → 算法;未知返回 false
    static bool hash_type_to_algorithm(const std::string& type,
                                       HashAlgorithm& out);
};

/**
 * @class MetalinkHandler
 * @brief Metalink 协议处理器
 */
class MetalinkHandler : public IProtocolHandler,
                        public IProtocolHandlerExtension,
                        public ITransferSessionProvider {
public:
    MetalinkHandler();
    ~MetalinkHandler() override;

    MetalinkHandler(const MetalinkHandler&) = delete;
    MetalinkHandler& operator=(const MetalinkHandler&) = delete;

    [[nodiscard]] std::string protocol_name() const override {
        return "metalink";
    }

    [[nodiscard]] std::vector<std::string> supported_schemes() const override;

    /// .meta4/.metalink 后缀(忽略 query/fragment)、file:// 与裸本地路径
    [[nodiscard]] bool can_handle(const std::string& url) const override;

    [[nodiscard]] FileInfo get_file_info(const std::string& url,
                                         const DownloadOptions& options)
        override;

    void download(DownloadTask::Ptr task, IEventListener* listener) override;

    [[nodiscard]] std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override;

    void pause(DownloadTask::Ptr task) override;

    void resume(DownloadTask::Ptr task, IEventListener* listener) override;

    void cancel(DownloadTask::Ptr task) override;

    /// 继承底层 HTTP handler 的续传能力(镜像下载走同一数据面)
    [[nodiscard]] bool supports_resume() const override { return true; }

    /// 排在 http(100)/hls(40) 之前,保证 http(s) URL 上 .meta4 后缀优先路由
    [[nodiscard]] int priority() const override { return 30; }

    void set_protocol_registry(ProtocolRegistry* registry) override {
        registry_ = registry;
    }


public:
    /// 内部接口：供 MetalinkTransferSession 转调的原生会话执行体。
    void run_transfer_session(
        const TransferSessionParameters& parameters,
        TransferEventEmitter& events, TransferWriteBarrier& writes,
        const std::function<bool()>& cancelled);

private:
    /// 获取 metalink 文档：本地直接读；http(s) 经 HTTP 原生 TransferSession
    /// 子会话抓取到临时文件。子会话终态只进局部桥，listener 仅收进度。
    std::string fetch_metalink_document_session(
        const std::string& url,
        const TransferSessionParameters& base_parameters,
        TransferWriteBarrier& writes,
        const std::function<bool()>& cancelled,
        IEventListener* listener = nullptr,
        TaskId listener_task_id = 0);

    /// 通过目标协议原生会话下载单个镜像到 part_path；成功且子会话完成返回
    /// true；父方取消/暂停返回 false；其余失败抛异常供换下一镜像。
    bool run_mirror_session(
        IProtocolHandler* target,
        const TransferSessionParameters& parent_parameters,
        const std::string& mirror_url, const std::string& part_path,
        IEventListener* listener, TaskId listener_task_id,
        TransferWriteBarrier& writes,
        const std::function<bool()>& cancelled);

    ProtocolRegistry* registry_ = nullptr;
};

/// Factory(与其他内置插件同款注册形态)
std::unique_ptr<IProtocolHandler> create_metalink_handler();

} // namespace protocols::metalink

} // namespace falcon
