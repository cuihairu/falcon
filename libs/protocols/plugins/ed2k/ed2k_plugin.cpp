/**
 * @file ed2k_plugin.cpp
 * @brief ED2K (eDonkey2000) 协议插件实现
 * @author Falcon Team
 * @date 2025-12-21
 */

#include "ed2k_plugin.hpp"
#include "ed2k_kad_client.hpp"
#include "ed2k_peer_client.hpp"
#include "ed2k_server_client.hpp"
#include <falcon/logger.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/protocol_registry.hpp>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <chrono>

namespace falcon {
namespace protocols {

//==============================================================================
// ed2k 文件链接官方格式解析（字段语义对齐 aMule ED2KLink.cpp / eMule
// CED2KFileLink）
//==============================================================================

namespace {

/// 按单字符分隔切分，保留空段（空段本身是格式错误，由调用方拒绝）
std::vector<std::string> ed2k_split(const std::string& s, char delim) {
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        const size_t pos = s.find(delim, start);
        if (pos == std::string::npos) {
            out.push_back(s.substr(start));
            break;
        }
        out.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return out;
}

bool ed2k_is_digits(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) {
               return std::isdigit(c) != 0;
           });
}

bool ed2k_is_hex32(const std::string& s) {
    return s.size() == 32 && std::all_of(s.begin(), s.end(), [](unsigned char c) {
               return std::isxdigit(c) != 0;
           });
}

/// percent-decode（%XX；非法转义原样保留；'+' 不转空格——文件名中 '+' 是合法字符）
std::string ed2k_url_decode(const std::string& encoded) {
    std::string decoded;
    decoded.reserve(encoded.size());
    for (size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] == '%' && i + 2 < encoded.size() &&
            std::isxdigit(static_cast<unsigned char>(encoded[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(encoded[i + 2]))) {
            decoded += static_cast<char>(
                std::stoul(encoded.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            decoded += encoded[i];
        }
    }
    return decoded;
}

/// 32 位十六进制 → 16 字节 MD4
std::array<uint8_t, 16> ed2k_md4_from_hex(const std::string& hex,
                                          const char* what = "hash") {
    if (!ed2k_is_hex32(hex)) {
        throw InvalidURLException(std::string("Invalid ED2K ") + what +
                                  " (expected 32 hex digits): " + hex);
    }
    std::array<uint8_t, 16> hash{};
    for (size_t i = 0; i < 16; ++i) {
        hash[i] = static_cast<uint8_t>(
            std::stoul(hex.substr(i * 2, 2), nullptr, 16));
    }
    return hash;
}

uint16_t ed2k_parse_port(const std::string& portStr, const char* what) {
    unsigned long port = 0;
    if (!ed2k_is_digits(portStr)) {
        throw InvalidURLException(std::string("Invalid ED2K ") + what +
                                  " port: " + portStr);
    }
    try {
        port = std::stoul(portStr);
    } catch (const std::exception&) {
        throw InvalidURLException(std::string("Invalid ED2K ") + what +
                                  " port: " + portStr);
    }
    if (port < 1 || port > 65535) {
        throw InvalidURLException(std::string("Invalid ED2K ") + what +
                                  " port: " + portStr);
    }
    return static_cast<uint16_t>(port);
}

/// 单个 peer 源：addr:port[:cryptoptions[:sourcehash]]
/// cryptoptions 为数字；0x80 位 = 源支持协议混淆，此时必须携带 sourcehash
ED2KLinkSource ed2k_parse_peer_source(const std::string& entry) {
    const std::vector<std::string> parts = ed2k_split(entry, ':');
    if (parts.size() < 2 || parts.size() > 4) {
        throw InvalidURLException("Invalid ED2K source entry (expected "
                                  "addr:port[:crypt[:hash]]): " +
                                  entry);
    }
    if (parts[0].empty()) {
        throw InvalidURLException("ED2K source entry has empty address: " +
                                  entry);
    }

    ED2KLinkSource source;
    source.address = parts[0];
    source.port = ed2k_parse_port(parts[1], "source");

    if (parts.size() >= 3) {
        source.crypt_options = parts[2];
        if (!ed2k_is_digits(source.crypt_options)) {
            throw InvalidURLException("Invalid ED2K source crypt options: " +
                                      entry);
        }
        if (parts.size() == 4) {
            source.source_hash = parts[3];
        }
        const bool obfuscated =
            (std::stoul(source.crypt_options) & 0x80) != 0;
        if (obfuscated && source.source_hash.empty()) {
            throw InvalidURLException("ED2K obfuscated source entry requires "
                                      "a source hash: " +
                                      entry);
        }
    }
    return source;
}

/// AICH 主哈希：20 字节 → 32 字符 base32（RFC 4648 字母表，大小写不敏感；
/// 规范化为大写返回）
std::string ed2k_parse_aich_hash(const std::string& value) {
    static const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    if (value.size() != 32) {
        throw InvalidURLException("Invalid ED2K AICH master hash (expected 32 "
                                  "base32 chars): " +
                                  value);
    }
    std::string normalized;
    normalized.reserve(value.size());
    for (char c : value) {
        const char upper =
            static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (alphabet.find(upper) == std::string::npos) {
            throw InvalidURLException("Invalid ED2K AICH master hash "
                                      "(non-base32 char): " +
                                      value);
        }
        normalized += upper;
    }
    return normalized;
}

} // namespace

ED2KFileLink parse_ed2k_file_link(const std::string& url) {
    // 形态：官方 ed2k://|file|...|/ 与本项目历史无竖线形态 ed2k://file|...|/
    const bool official = url.rfind("ed2k://|", 0) == 0;
    const bool legacy = !official && url.rfind("ed2k://", 0) == 0;
    if (!official && !legacy) {
        throw InvalidURLException("Invalid ED2K URL format");
    }

    const std::vector<std::string> tokens = ed2k_split(url, '|');
    // 官方形态 tokens[0]=="ed2k://"，tokens[1]==类型；历史形态 tokens[0]=="ed2k://<类型>"
    size_t first = 2;
    std::string type;
    if (official) {
        if (tokens.size() < 2) {
            throw InvalidURLException("Invalid ED2K URL: missing link type");
        }
        type = tokens[1];
    } else {
        first = 1;
        type = tokens[0].substr(7);
    }

    if (type.empty() ||
        !std::all_of(type.begin(), type.end(), [](unsigned char c) {
            return std::isalnum(c) != 0;
        })) {
        throw InvalidURLException("Invalid ED2K URL format");
    }
    if (type == "server" || type == "serverlist") {
        throw UnsupportedProtocolException("ED2K " + type +
                                           " links not supported in this context");
    }
    if (type != "file") {
        throw InvalidURLException("Unsupported ED2K link type: " + type);
    }

    // 文件链接必备字段：name|size|hash|/（末段必须为 "/"）
    if (tokens.size() < first + 4) {
        throw InvalidURLException("Insufficient ED2K file link parameters");
    }
    if (tokens.back() != "/") {
        throw InvalidURLException("ED2K file link must end with '/'");
    }

    ED2KFileLink link;
    if (tokens[first].empty()) {
        throw InvalidURLException("ED2K file link has empty file name");
    }
    link.filename = ed2k_url_decode(tokens[first]);

    const std::string& sizeToken = tokens[first + 1];
    if (!ed2k_is_digits(sizeToken)) {
        throw InvalidURLException("Invalid ED2K file size: " + sizeToken);
    }
    try {
        link.file_size = std::stoull(sizeToken);
    } catch (const std::exception&) {
        throw InvalidURLException("ED2K file size out of range: " + sizeToken);
    }
    if (link.file_size == 0) {
        throw InvalidURLException("ED2K file size must be positive");
    }

    link.hash = ed2k_md4_from_hex(tokens[first + 2]);

    // 可选字段段（官方扩展字段跟在首个 "/" 之后，逐段以竖线分隔）
    for (size_t i = first + 3; i + 1 < tokens.size(); ++i) {
        const std::string& field = tokens[i];
        if (field == "/") {
            continue; // 段间分隔
        }
        if (field.empty()) {
            throw InvalidURLException("ED2K file link has empty field");
        }
        if (field.rfind("sources,", 0) == 0) {
            for (const std::string& entry : ed2k_split(field.substr(8), ',')) {
                if (entry.empty()) {
                    throw InvalidURLException(
                        "ED2K file link has empty source entry");
                }
                link.sources.push_back(ed2k_parse_peer_source(entry));
            }
        } else if (field.rfind("p=", 0) == 0) {
            for (const std::string& segment : ed2k_split(field.substr(2), ':')) {
                link.block_hashes.push_back(
                    ed2k_md4_from_hex(segment, "block hash"));
            }
        } else if (field.rfind("h=", 0) == 0) {
            if (!link.aich_master_hash.empty()) {
                throw InvalidURLException(
                    "ED2K file link has duplicate AICH field");
            }
            link.aich_master_hash = ed2k_parse_aich_hash(field.substr(2));
        } else if (field.rfind("s=", 0) == 0) {
            const std::string value = field.substr(2);
            if (value.empty()) {
                throw InvalidURLException(
                    "ED2K file link has empty source field");
            }
            if (value.rfind("http://", 0) == 0 ||
                value.rfind("https://", 0) == 0) {
                link.web_sources.push_back(value);
            } else {
                link.sources.push_back(ed2k_parse_peer_source(value));
            }
        } else {
            throw InvalidURLException("Unknown ED2K link field: " +
                                      field.substr(0, 32));
        }
    }

    return link;
}

//==============================================================================
// ED2KHandler 实现
//==============================================================================

ED2KHandler::ED2KHandler() {
    FALCON_LOG_INFO("ED2K handler initialized");
}

ED2KHandler::~ED2KHandler() {
    // 停止所有活动任务：置取消位后等各会话收口（done_cv）——join 会与
    // 工作线程的取锁收口互等死锁，线程对象由工作线程收口时自脱钩
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        for (auto& pair : activeTasks_) {
            pair.second->cancelled.store(true);
            pair.second->running.store(false);
        }
    }
    std::vector<std::shared_ptr<TaskContext>> pending;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        pending.reserve(activeTasks_.size());
        for (auto& pair : activeTasks_) {
            pending.push_back(pair.second);
        }
    }
    for (auto& ctx : pending) {
        std::unique_lock<std::mutex> lock(tasksMutex_);
        ctx->done_cv.wait(lock, [&ctx] { return ctx->done; });
    }
    std::lock_guard<std::mutex> lock(tasksMutex_);
    activeTasks_.clear();
}

std::vector<std::string> ED2KHandler::supported_schemes() const {
    return {"ed2k"};
}

bool ED2KHandler::can_handle(const std::string& url) const {
    return url.find("ed2k://") == 0;
}

FileInfo ED2KHandler::get_file_info(const std::string& url,
                                    const DownloadOptions& /*options*/) {
    FileInfo info;
    info.url = url;
    info.supports_resume = true;

    try {
        ED2KFileInfo fileInfo = parseED2KUrl(url);
        info.filename = fileInfo.filename;
        info.total_size = fileInfo.filesize;
    } catch (const std::exception& e) {
        FALCON_LOG_ERROR("Failed to parse ED2K URL: {}", e.what());
        throw InvalidURLException("Invalid ED2K URL: " + url);
    }

    return info;
}

void ED2KHandler::download(DownloadTask::Ptr task, IEventListener* listener) {
    try {
        // 解析 ED2K 链接
        ED2KFileInfo fileInfo = parseED2KUrl(task->url());

        FALCON_LOG_INFO("Starting ED2K download: {} ({} bytes)",
                       fileInfo.filename, fileInfo.filesize);

        // 创建任务上下文
        auto ctx = std::make_shared<TaskContext>();
        ctx->task = task;
        ctx->listener = listener;
        ctx->fileInfo = std::move(fileInfo);
        ctx->running.store(true);
        ctx->downloadedBytes = 0;

        // 保存任务上下文
        {
            std::lock_guard<std::mutex> lock(tasksMutex_);
            activeTasks_[task->id()] = ctx;
        }

        // 启动下载线程
        ctx->downloadThread = std::thread([this, ctx]() {
            downloadThreadMain(ctx);
        });

        // 标记任务开始
        task->mark_started();

    } catch (const std::exception& e) {
        FALCON_LOG_ERROR("Failed to start ED2K download: {}", e.what());
        task->set_status(TaskStatus::Failed);
        task->set_error(e.what());
        throw;
    }
}

void ED2KHandler::pause(DownloadTask::Ptr task) {
    std::lock_guard<std::mutex> lock(tasksMutex_);
    auto it = activeTasks_.find(task->id());
    if (it != activeTasks_.end()) {
        it->second->paused.store(true);
        FALCON_LOG_DEBUG("ED2K download paused: {}", task->id());
    }
}

void ED2KHandler::resume(DownloadTask::Ptr task, IEventListener* listener) {
    std::lock_guard<std::mutex> lock(tasksMutex_);
    auto it = activeTasks_.find(task->id());
    if (it != activeTasks_.end()) {
        it->second->paused.store(false);
        it->second->listener = listener;
        FALCON_LOG_DEBUG("ED2K download resumed: {}", task->id());
    }
}

void ED2KHandler::cancel(DownloadTask::Ptr task) {
    std::shared_ptr<TaskContext> ctx;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        auto it = activeTasks_.find(task->id());
        if (it != activeTasks_.end()) {
            it->second->cancelled.store(true);
            it->second->running.store(false);
            ctx = it->second;
        }
    }
    if (ctx == nullptr) {
        return;
    }
    // 等会话收口再返回（表项由工作线程收口时摘除）。不 join：持锁 join
    // 与工作线程的取锁收口互等死锁，且工作线程是线程对象的最终持有者
    {
        std::unique_lock<std::mutex> lock(tasksMutex_);
        ctx->done_cv.wait(lock, [&ctx] { return ctx->done; });
    }
    FALCON_LOG_INFO("ED2K download cancelled: {}", task->id());
}

//==============================================================================
// 私有方法实现
//==============================================================================

ED2KHandler::ED2KFileInfo ED2KHandler::parseED2KUrl(const std::string& ed2kUrl) {
    // 类型分发与字段校验集中在 parse_ed2k_file_link：
    // file → 正常解析；server/serverlist → UnsupportedProtocolException；
    // 其余类型 / 格式错误 → InvalidURLException（消息含具体原因）
    return parseFileLink(parse_ed2k_file_link(ed2kUrl));
}

ED2KHandler::ED2KFileInfo ED2KHandler::parseFileLink(const ED2KFileLink& link) {
    ED2KFileInfo info;
    info.filename = link.filename;
    info.filesize = link.file_size;
    info.hash = link.hash;
    info.sources.reserve(link.sources.size());
    for (const ED2KLinkSource& source : link.sources) {
        info.sources.push_back(source.address + ":" + std::to_string(source.port));
    }
    info.web_sources = link.web_sources;
    info.block_hashes.reserve(link.block_hashes.size());
    for (const auto& blockHash : link.block_hashes) {
        info.block_hashes.push_back(hashToString(blockHash));
    }
    info.aich = link.aich_master_hash;
    return info;
}

ED2KHandler::ServerInfo ED2KHandler::parseServerLink(const std::vector<std::string>& params) {
    ServerInfo info;

    if (params.size() < 2) {
        throw InvalidURLException("Insufficient ED2K server link parameters");
    }

    // 解析主机和端口
    size_t colonPos = params[0].find(':');
    if (colonPos == std::string::npos) {
        throw InvalidURLException("Invalid server format, expected host:port");
    }

    info.host = params[0].substr(0, colonPos);
    try {
        info.port = static_cast<uint16_t>(std::stoul(params[0].substr(colonPos + 1)));
    } catch (...) {
        throw InvalidURLException("Invalid server port");
    }

    // 解析服务器名称（可选）
    if (params.size() > 2) {
        info.name = urlDecode(params[1]);
    }

    return info;
}

std::string ED2KHandler::urlDecode(const std::string& encoded) {
    std::string decoded;
    for (size_t i = 0; i < encoded.length(); ++i) {
        if (encoded[i] == '%' && i + 2 < encoded.length()) {
            // 解码 %XX 格式
            int hex;
            std::istringstream iss(encoded.substr(i + 1, 2));
            if (iss >> std::hex >> hex) {
                decoded += static_cast<char>(hex);
                i += 2;
            } else {
                decoded += encoded[i];
            }
        } else if (encoded[i] == '+') {
            decoded += ' ';
        } else {
            decoded += encoded[i];
        }
    }
    return decoded;
}

std::string ED2KHandler::hashToString(const std::array<uint8_t, 16>& hash) {
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (uint8_t byte : hash) {
        oss << std::setw(2) << static_cast<int>(byte);
    }
    return oss.str();
}

void ED2KHandler::downloadThreadMain(std::shared_ptr<TaskContext> ctx) {
    FALCON_LOG_DEBUG("ED2K download thread started for: {}", ctx->fileInfo.filename);

    auto& fileInfo = ctx->fileInfo;

    // 通知开始下载
    if (ctx->listener) {
        ProgressInfo info;
        info.task_id = ctx->task->id();
        info.downloaded_bytes = ctx->downloadedBytes;
        info.total_bytes = fileInfo.filesize;
        info.progress = info.total_bytes > 0
                            ? static_cast<float>(info.downloaded_bytes) /
                                  static_cast<float>(info.total_bytes)
                            : 0.0f;
        ctx->listener->on_progress(info);
    }

    // 尝试从源地址下载
    if (!fileInfo.sources.empty()) {
        downloadFromSources(ctx);
    } else {
        // 链接未嵌源地址（ED2K-004/005）：经进程级服务器表与 Kad 节点表
        // 按文件哈希查源，发现节点后接显式源下载路径
        const std::vector<std::string> servers = ed2k::ed2k_server_list();
        const std::vector<std::string> kad_nodes = ed2k::ed2k_kad_node_list();
        if (servers.empty() && kad_nodes.empty()) {
            FALCON_LOG_ERROR(
                "ED2K link has no source addresses and neither an eD2K "
                "server nor a Kad node is configured for source discovery");
            ctx->task->set_status(TaskStatus::Failed);
            ctx->task->set_error(
                "No source addresses available in ED2K link and no eD2K "
                "server or Kad node configured");
        } else {
            std::vector<std::string> discovered;
            unsigned low_id_dropped = 0;
            std::vector<std::string> failures;
            for (const auto& server : servers) {
                if (ctx->cancelled.load()) {
                    break;
                }
                const size_t sep = server.rfind(':');
                if (sep == std::string::npos) {
                    failures.push_back(server + ": bad server spec");
                    continue;
                }
                uint16_t port = 0;
                try {
                    port = static_cast<uint16_t>(
                        std::stoul(server.substr(sep + 1)));
                } catch (const std::exception&) {
                    failures.push_back(server + ": bad server port");
                    continue;
                }
                const std::string host = server.substr(0, sep);

                const ed2k::Ed2kServerQueryResult found =
                    ed2k::ed2k_find_sources(
                        host, port, fileInfo.hash, fileInfo.filesize,
                        ed2k::Ed2kServerClientConfig{}, &ctx->cancelled);
                if (!found.ok) {
                    failures.push_back(server + ": " + found.error);
                    continue;
                }
                low_id_dropped += found.low_id_dropped;
                FALCON_LOG_INFO(
                    "ED2K server {} answered: {} sources ({} low-id "
                    "dropped, users {}, files {})",
                    server, found.sources.size(), found.low_id_dropped,
                    found.server_users, found.server_files);
                for (const auto& source : found.sources) {
                    if (std::find(discovered.begin(), discovered.end(),
                                  source) == discovered.end()) {
                        discovered.push_back(source);
                    }
                }
                if (discovered.size() >= 4) {
                    break;  // 够用即停，不再多问服务器
                }
            }

            // ED2K-005：Kad 节点按哈希查源（服务器查空或查完仍不足时
            // 补问；仅 Kad 配置时这里就是唯一发现面——验收走此路径）
            for (const auto& node : kad_nodes) {
                if (ctx->cancelled.load() || discovered.size() >= 4) {
                    break;
                }
                const size_t sep = node.rfind(':');
                if (sep == std::string::npos) {
                    failures.push_back(node + ": bad kad node spec");
                    continue;
                }
                uint16_t port = 0;
                try {
                    port = static_cast<uint16_t>(
                        std::stoul(node.substr(sep + 1)));
                } catch (const std::exception&) {
                    failures.push_back(node + ": bad kad node port");
                    continue;
                }
                const std::string host = node.substr(0, sep);

                const ed2k::Ed2kKadQueryResult found =
                    ed2k::ed2k_kad_find_sources(
                        host, port, fileInfo.hash, fileInfo.filesize,
                        ed2k::Ed2kKadClientConfig{}, &ctx->cancelled);
                if (!found.ok) {
                    failures.push_back(node + ": " + found.error);
                    continue;
                }
                FALCON_LOG_INFO(
                    "Kad node {} answered: {} direct sources ({} raw hits, "
                    "{} unusable dropped, bootstrap contacts {}, kad "
                    "version {})",
                    node, found.sources.size(), found.raw_hits,
                    found.unusable_dropped, found.bootstrap_contacts,
                    found.responder_version);
                for (const auto& source : found.sources) {
                    if (std::find(discovered.begin(), discovered.end(),
                                  source) == discovered.end()) {
                        discovered.push_back(source);
                    }
                }
            }

            if (discovered.empty()) {
                std::string message =
                    "eD2K source discovery (server + Kad) found no sources";
                for (const auto& failure : failures) {
                    message += "; " + failure;
                }
                FALCON_LOG_ERROR("{}", message);
                ctx->task->set_status(TaskStatus::Failed);
                ctx->task->set_error(message);
            } else {
                FALCON_LOG_INFO(
                    "ED2K download proceeding with {} discovered sources "
                    "({} low-id dropped)",
                    discovered.size(), low_id_dropped);
                fileInfo.sources = discovered;
                downloadFromSources(ctx);
            }
        }
    }

    // 清理：摘表 + 置收口位 + 把自身线程对象 move 出 ctx（ctx 的最后
    // 一个引用就在本线程的 lambda 里，可 join 的线程对象随 ctx 在本线程
    // 析构会 terminate），脱钩在锁外做；done 落位后控制面即可放行
    std::thread self;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        activeTasks_.erase(ctx->task->id());
        ctx->done = true;
        self = std::move(ctx->downloadThread);
    }
    ctx->done_cv.notify_all();
    if (self.joinable()) {
        self.detach();
    }

    FALCON_LOG_DEBUG("ED2K download thread ended for: {}", fileInfo.filename);
}

void ED2KHandler::downloadFromSources(std::shared_ptr<TaskContext> ctx) {
    auto& fileInfo = ctx->fileInfo;

    FALCON_LOG_INFO("Downloading from {} ED2K peer sources (eD2K session)",
                    fileInfo.sources.size());

    // 显式 peer 源走 eD2K peer 会话（握手/排队/块传输，ED2K-002）；
    // 输出文件由 sink 在本线程独占定位写，HTTP 委托面不再介入 peer 源
    std::ofstream out(ctx->task->output_path(),
                      std::ios::binary | std::ios::trunc);
    if (!out) {
        ctx->task->set_status(TaskStatus::Failed);
        ctx->task->set_error("cannot open output file: " +
                             ctx->task->output_path());
        return;
    }

    std::string last_error;
    for (const auto& source : fileInfo.sources) {
        if (ctx->cancelled.load()) {
            break;
        }
        // 源形如 addr:port（parseFileLink 产物）；拆回 host + port
        const size_t sep = source.rfind(':');
        if (sep == std::string::npos) {
            last_error = "bad peer source: " + source;
            continue;
        }
        uint16_t port = 0;
        try {
            port = static_cast<uint16_t>(
                std::stoul(source.substr(sep + 1)));
        } catch (const std::exception&) {
            last_error = "bad peer port: " + source;
            continue;
        }
        const std::string host = source.substr(0, sep);

        const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
            host, port, fileInfo.hash, fileInfo.filesize,
            [&](uint64_t offset, const uint8_t* data, size_t len) {
                out.seekp(static_cast<std::streamoff>(offset));
                out.write(reinterpret_cast<const char*>(data),
                          static_cast<std::streamsize>(len));
                return out.good();
            },
            [&](uint64_t received, uint64_t total) {
                if (ctx->listener != nullptr) {
                    ProgressInfo info;
                    info.task_id = ctx->task->id();
                    info.downloaded_bytes = received;
                    info.total_bytes = total;
                    info.progress =
                        total > 0
                            ? static_cast<float>(received) /
                                  static_cast<float>(total)
                            : 0.0f;
                    ctx->listener->on_progress(info);
                }
            },
            &ctx->cancelled);
        if (result.ok && !ctx->cancelled.load()) {
            out.flush();
            if (!out) {
                ctx->task->set_status(TaskStatus::Failed);
                ctx->task->set_error("flush failed on output file");
                return;
            }
            FALCON_LOG_INFO("ED2K peer download complete: {} bytes from {} "
                            "(peer: {})",
                            result.bytes_received, source, result.peer_name);
            ctx->task->set_status(TaskStatus::Completed);
            return;
        }
        last_error =
            result.error.empty() ? "peer session failed" : result.error;
        FALCON_LOG_WARN("ED2K peer source failed: {} ({})", source,
                        last_error);
    }
    // 取消收口：任务状态已由取消路径落 Cancelled，不得翻成 Failed
    if (!last_error.empty() && !ctx->cancelled.load()) {
        ctx->task->set_status(TaskStatus::Failed);
        ctx->task->set_error("ED2K peer download failed: " + last_error);
    }
}

void ED2KHandler::delegateDownload(std::shared_ptr<TaskContext> ctx, const std::string& url) {
    std::lock_guard<std::mutex> lock(registryMutex_);

    if (!registry_) {
        FALCON_LOG_ERROR("ProtocolRegistry not set for ED2K handler");
        return;
    }

    auto* targetHandler = registry_->get_handler_for_url(url);
    if (!targetHandler) {
        FALCON_LOG_ERROR("No handler found for URL: {}", url);
        return;
    }

    FALCON_LOG_INFO("Delegating ED2K download to {} handler for: {}",
                   targetHandler->protocol_name(), url);

    try {
        // 使用目标处理器进行下载
        targetHandler->download(ctx->task, ctx->listener);

        // 等待下载完成
        int waitCount = 0;
        while (ctx->running.load() && !ctx->cancelled.load() && waitCount < 30000) {
            auto status = ctx->task->status();
            if (status == TaskStatus::Completed || status == TaskStatus::Failed ||
                status == TaskStatus::Cancelled) {
                break;
            }

            if (ctx->paused.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            ++waitCount;

            // 定期通知进度
            if (waitCount % 10 == 0 && ctx->listener) {
                ProgressInfo info;
                info.task_id = ctx->task->id();
                info.downloaded_bytes = ctx->task->downloaded_bytes();
                info.total_bytes = ctx->task->total_bytes();
                info.progress = info.total_bytes > 0
                                    ? static_cast<float>(info.downloaded_bytes) /
                                          static_cast<float>(info.total_bytes)
                                    : 0.0f;
                ctx->listener->on_progress(info);
            }
        }
    } catch (const std::exception& e) {
        FALCON_LOG_ERROR("Delegated download failed: {}", e.what());
    }
}

//==============================================================================
// Factory function
//==============================================================================

std::unique_ptr<IProtocolHandler> create_ed2k_handler() {
    return std::make_unique<ED2KHandler>();
}

} // namespace protocols
} // namespace falcon
