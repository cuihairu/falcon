/**
 * @file ed2k_plugin.cpp
 * @brief ED2K (eDonkey2000) 协议插件实现
 * @author Falcon Team
 * @date 2025-12-21
 */

#include "ed2k_plugin.hpp"
#include "../legacy_session_bridge.hpp"
#include "ed2k_kad_client.hpp"
#include "ed2k_peer_client.hpp"
#include "ed2k_server_client.hpp"
#include "md4.hpp"
#include <falcon/logger.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/protocol_registry.hpp>
#include <falcon/output_committer.hpp>
#include <falcon/protocols/fs_rename.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <chrono>
#include <functional>
#include <limits>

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

namespace {

/**
 * @class ED2KWebDelegateListener
 * @brief 网页源委托的事件防火墙（同 thunder/metalink 的影子任务机制）
 *
 * 影子任务（承载网页源 URL 的同 id 替身）不进 TaskManager，其状态变化
 * 不得污染真任务状态机——真任务终态由 ED2KHandler 校验后统一驱动；
 * 进度/错误/文件信息透传给上层监听者（影子 id = 真任务 id）。
 */
class ED2KWebDelegateListener final : public IEventListener {
public:
    ED2KWebDelegateListener(TaskId task_id, IEventListener* upstream)
        : task_id_(task_id), upstream_(upstream) {}

    void on_status_changed(TaskId, TaskStatus, TaskStatus) override {
        // 吞掉：影子状态与真任务无关
    }
    void on_progress(const ProgressInfo& info) override {
        if (upstream_) upstream_->on_progress(info);
    }
    void on_error(TaskId, const std::string& message) override {
        if (upstream_) upstream_->on_error(task_id_, message);
    }
    void on_file_info(TaskId, const FileInfo& info) override {
        if (upstream_) upstream_->on_file_info(task_id_, info);
    }
    BytesPerSecond query_speed_limit(TaskId) override {
        return upstream_ ? upstream_->query_speed_limit(task_id_) : 0;
    }

private:
    TaskId task_id_;
    IEventListener* upstream_;
};

/// 网页源内容校验（ED2K-006 验收「请求链接提供的真实 URL 并校验」）：
/// 字节数与 eD2K 文件 MD4 双比对；MD4 流式计算，不整文件进内存
bool verify_web_source_content(const std::string& path,
                               uint64_t expected_size,
                               const std::array<uint8_t, 16>& expected_hash,
                               std::string& detail,
                               std::array<uint8_t, 16>* calculated_hash = nullptr) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        detail = "cannot open downloaded content";
        return false;
    }
    ed2k::Md4 digest;
    char buffer[65536];
    uint64_t total = 0;
    while (in.read(buffer, static_cast<std::streamsize>(sizeof(buffer))) ||
           in.gcount() > 0) {
        const size_t got = static_cast<size_t>(in.gcount());
        digest.update(reinterpret_cast<const uint8_t*>(buffer), got);
        total += got;
        if (total > expected_size) {
            break;  // 大小已不符，早停不再读
        }
    }
    if (total != expected_size) {
        detail = "size mismatch (expected " + std::to_string(expected_size) +
                 ", got " + std::to_string(total) + ")";
        return false;
    }
    const auto calculated = digest.finish();
    if (calculated_hash) *calculated_hash = calculated;
    if (calculated != expected_hash) {
        detail = "MD4 mismatch";
        return false;
    }
    return true;
}

//==============================================================================
// 续传状态边车（ED2K-007）：<output>.falcon.ed2k
//
// 纯文本自描述，逐块验过后原子重写（tmp + rename）：
//   falcon-ed2k-resume v1
//   hash <32 hex>        文件 eD2K MD4（与本任务不一致即整份作废）
//   size <bytes>         文件字节数
//   part <bytes>         分块边界（与 kEd2kPartSize 不一致即作废）
//   verified <i,j,...>   已验块序号（逗号分隔；可为空行值）
// 下载完成移除；进程重启后由 load_resume_state 采用，已验块不再请求。
//==============================================================================

struct Ed2kResumeState {
    std::array<uint8_t, 16> hash{};
    uint64_t file_size = 0;
    uint64_t part_size = 0;
    std::vector<uint32_t> verified;
};

/// 解析边车；任何形制不符返回 false（边车可能是旧任务残留或被截断，
/// 调用方回退全新下载，不视为错误）
bool load_resume_state(const std::string& path, Ed2kResumeState& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    std::string line;
    if (!std::getline(in, line) || line != "falcon-ed2k-resume v1") {
        return false;
    }
    if (!std::getline(in, line) || line.rfind("hash ", 0) != 0) {
        return false;
    }
    try {
        out.hash = ed2k_md4_from_hex(line.substr(5), "resume hash");
    } catch (const std::exception&) {
        return false;
    }
    if (!std::getline(in, line) || line.rfind("size ", 0) != 0) {
        return false;
    }
    try {
        out.file_size = std::stoull(line.substr(5));
    } catch (const std::exception&) {
        return false;
    }
    if (!std::getline(in, line) || line.rfind("part ", 0) != 0) {
        return false;
    }
    try {
        out.part_size = std::stoull(line.substr(5));
    } catch (const std::exception&) {
        return false;
    }
    out.verified.clear();
    if (!std::getline(in, line) || line.rfind("verified ", 0) != 0) {
        return false;
    }
    std::istringstream list(line.substr(9));
    std::string item;
    while (std::getline(list, item, ',')) {
        if (item.empty()) {
            continue;
        }
        if (!ed2k_is_digits(item)) {
            return false;
        }
        try {
            out.verified.push_back(
                static_cast<uint32_t>(std::stoul(item)));
        } catch (const std::exception&) {
            return false;
        }
    }
    return true;
}

std::string resume_hash_hex(const std::array<uint8_t, 16>& hash) {
    static const char* digits = "0123456789abcdef";
    std::string hex;
    hex.reserve(32);
    for (const uint8_t byte : hash) {
        hex += digits[byte >> 4];
        hex += digits[byte & 0x0F];
    }
    return hex;
}

/// 原子重写边车：tmp 落盘 + rename（Windows 上 sharing violation 是
/// transient，统一走 rename_with_retry）
bool save_resume_state(const std::string& path,
                       const Ed2kResumeState& state) {
    std::string blob = "falcon-ed2k-resume v1\nhash " +
                       resume_hash_hex(state.hash) +
                       "\nsize " + std::to_string(state.file_size) +
                       "\npart " + std::to_string(state.part_size) +
                       "\nverified ";
    for (size_t i = 0; i < state.verified.size(); ++i) {
        if (i != 0) {
            blob += ',';
        }
        blob += std::to_string(state.verified[i]);
    }
    blob += '\n';
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << blob;
        f.flush();
        if (!f) {
            return false;
        }
    }
    const auto rr = detail::rename_with_retry(tmp, path);
    return rr.ok;
}

bool verify_ed2k_file(const std::string& path, uint64_t expected_size,
                      const std::array<uint8_t, 16>& expected_hash,
                      std::array<uint8_t, 16>& calculated_hash) {
    std::error_code size_ec;
    if (std::filesystem::file_size(path, size_ec) != expected_size || size_ec) {
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    std::vector<uint8_t> part_hashes;
    std::array<uint8_t, 65536> buffer{};
    uint64_t remaining = expected_size;
    std::size_t parts = 0;
    while (remaining > 0) {
        const uint64_t part_size = std::min<uint64_t>(remaining, kEd2kPartSize);
        uint64_t part_remaining = part_size;
        ed2k::Md4 part_digest;
        while (part_remaining > 0) {
            const auto amount = static_cast<std::streamsize>(
                std::min<uint64_t>(part_remaining, buffer.size()));
            input.read(reinterpret_cast<char*>(buffer.data()), amount);
            if (input.gcount() != amount) return false;
            part_digest.update(buffer.data(), static_cast<std::size_t>(amount));
            part_remaining -= static_cast<uint64_t>(amount);
        }
        const auto part_hash = part_digest.finish();
        part_hashes.insert(part_hashes.end(), part_hash.begin(), part_hash.end());
        ++parts;
        remaining -= part_size;
    }
    if (parts == 1) {
        std::copy_n(part_hashes.begin(), calculated_hash.size(),
                    calculated_hash.begin());
    } else {
        ed2k::Md4 root_digest;
        root_digest.update(part_hashes.data(), part_hashes.size());
        calculated_hash = root_digest.finish();
    }
    return calculated_hash == expected_hash;
}

struct Ed2kSourceDiscoveryResult {
    std::vector<std::string> sources;
    std::string error;
};

Ed2kSourceDiscoveryResult discover_ed2k_sources(
    const ED2KFileLink& link, const std::function<bool()>& should_stop) {
    Ed2kSourceDiscoveryResult result;
    const auto servers = ed2k::ed2k_server_list();
    const auto kad_nodes = ed2k::ed2k_kad_node_list();
    if (servers.empty() && kad_nodes.empty()) {
        result.error = "No source addresses available and neither an eD2K "
                       "server nor a Kad node is configured";
        return result;
    }

    std::vector<std::string> failures;
    auto parse_endpoint = [](const std::string& endpoint,
                             std::string& host, uint16_t& port) {
        const size_t separator = endpoint.rfind(':');
        if (separator == std::string::npos || separator == 0 ||
            separator + 1 == endpoint.size()) return false;
        try {
            size_t consumed = 0;
            const auto parsed = std::stoul(endpoint.substr(separator + 1),
                                           &consumed);
            if (consumed != endpoint.size() - separator - 1 || parsed == 0 ||
                parsed > std::numeric_limits<uint16_t>::max()) return false;
            host = endpoint.substr(0, separator);
            port = static_cast<uint16_t>(parsed);
            return true;
        } catch (const std::exception&) {
            return false;
        }
    };
    auto append_unique = [&](const std::vector<std::string>& found) {
        for (const auto& source : found) {
            if (std::find(result.sources.begin(), result.sources.end(), source) ==
                result.sources.end()) result.sources.push_back(source);
        }
    };

    for (const auto& server : servers) {
        if (should_stop() || result.sources.size() >= 4) break;
        std::string host;
        uint16_t port = 0;
        if (!parse_endpoint(server, host, port)) {
            failures.push_back(server + ": invalid server endpoint");
            continue;
        }
        ed2k::Ed2kServerClientConfig config;
        config.stop_requested = should_stop;
        const auto found = ed2k::ed2k_find_sources(
            host, port, link.hash, link.file_size, config);
        if (!found.ok) {
            failures.push_back(server + ": " + found.error);
            continue;
        }
        append_unique(found.sources);
    }

    for (const auto& node : kad_nodes) {
        if (should_stop() || result.sources.size() >= 4) break;
        std::string host;
        uint16_t port = 0;
        if (!parse_endpoint(node, host, port)) {
            failures.push_back(node + ": invalid Kad endpoint");
            continue;
        }
        ed2k::Ed2kKadClientConfig config;
        config.stop_requested = should_stop;
        const auto found = ed2k::ed2k_kad_find_sources(
            host, port, link.hash, link.file_size, config);
        if (!found.ok) {
            failures.push_back(node + ": " + found.error);
            continue;
        }
        append_unique(found.sources);
    }

    if (result.sources.empty()) {
        result.error = "eD2K source discovery (server + Kad) found no sources";
        for (const auto& failure : failures) result.error += "; " + failure;
    }
    return result;
}

class Ed2kWebSourceEventBridge final : public TransferEventSink {
public:
    Ed2kWebSourceEventBridge(TransferEventEmitter& outer, Bytes total)
        : outer_(outer), total_(total) {}

    bool publish(const TransferEvent& event) override {
        switch (event.kind) {
            case TransferEventKind::Progress:
                outer_.emit(TransferEventKind::Progress,
                            std::min<Bytes>(event.downloaded, total_), total_,
                            event.speed);
                break;
            case TransferEventKind::Completed:
                completed_ = true;
                break;
            case TransferEventKind::Failed:
                error_ = event.value;
                break;
            case TransferEventKind::Preparing:
            case TransferEventKind::FileInfo:
            case TransferEventKind::OutputReady:
            case TransferEventKind::Telemetry:
            case TransferEventKind::Verification:
            case TransferEventKind::Paused:
            case TransferEventKind::Cancelled:
                break;
        }
        return true;
    }

    bool completed() const noexcept { return completed_; }
    const std::string& error() const noexcept { return error_; }

private:
    TransferEventEmitter& outer_;
    Bytes total_;
    bool completed_ = false;
    std::string error_;
};

class Ed2kPeerTransferSession final : public TransferSession {
public:
    Ed2kPeerTransferSession(TransferSessionParameters parameters,
                            ED2KFileLink link, ProtocolRegistry* registry)
        : parameters_(std::move(parameters)), link_(std::move(link)),
          registry_(registry) {}

    const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    Capabilities capabilities() const noexcept override {
        return {false, true, false};
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override {
        if (cancelled()) return;
        std::vector<ED2KLinkSource> sources = link_.sources;
        std::string last_error;
        if (sources.empty()) {
            if (!ed2k::ed2k_server_list().empty() ||
                !ed2k::ed2k_kad_node_list().empty()) {
                const auto discovered = discover_ed2k_sources(
                    link_, [&] { return cancelled() || writes.closed(); });
                if (cancelled() || writes.closed()) return;
                last_error = discovered.error;
                for (const auto& source : discovered.sources) {
                    const auto separator = source.rfind(':');
                    if (separator == std::string::npos || separator == 0) continue;
                    try {
                        const auto port = std::stoul(source.substr(separator + 1));
                        if (port == 0 || port > std::numeric_limits<uint16_t>::max()) {
                            continue;
                        }
                        sources.push_back({source.substr(0, separator),
                                           static_cast<uint16_t>(port)});
                    } catch (const std::exception&) {
                        continue;
                    }
                }
                if (sources.empty() && last_error.empty()) {
                    last_error = "ED2K discovery returned no usable peers";
                }
            } else if (link_.web_sources.empty()) {
                last_error = "No source addresses available and neither an "
                             "eD2K server nor a Kad node is configured";
            }
        }
        FileInfo file_info = parameters_.file_info;
        file_info.url = parameters_.url;
        file_info.filename = link_.filename;
        file_info.total_size = link_.file_size;
        file_info.supports_resume = true;
        events.emit(TransferEventKind::Preparing);
        events.emit(TransferEventKind::FileInfo, 0, link_.file_size, 0, {}, file_info);
        events.emit(TransferEventKind::Progress, 0, link_.file_size);

        if (sources.empty() && link_.web_sources.empty()) {
            throw NetworkException(last_error.empty()
                                       ? "ED2K source discovery found no sources"
                                       : last_error);
        }
        const std::string partial_path = parameters_.output_path + ".falcon.tmp";
        const std::string resume_path = parameters_.output_path + ".falcon.ed2k";
        Ed2kResumeState resume_state;
        std::vector<uint32_t> preverified;
        if (load_resume_state(resume_path, resume_state) &&
            resume_state.hash == link_.hash &&
            resume_state.file_size == link_.file_size &&
            resume_state.part_size == kEd2kPartSize) {
            uint64_t needed_end = 0;
            for (const uint32_t block : resume_state.verified) {
                const uint64_t begin =
                    static_cast<uint64_t>(block) * kEd2kPartSize;
                needed_end = std::max(
                    needed_end, std::min(begin + kEd2kPartSize, link_.file_size));
            }
            std::error_code ec;
            const auto existing = std::filesystem::file_size(partial_path, ec);
            if (!ec && existing >= needed_end) {
                preverified = resume_state.verified;
            }
        }

        std::fstream output;
        if (!sources.empty()) {
            const auto mode = std::ios::binary | std::ios::in | std::ios::out |
                              (preverified.empty() ? std::ios::trunc : std::ios::openmode{});
            output.open(partial_path, mode);
            if (!output) {
                throw FileIOException("Cannot open ED2K session output: " + partial_path);
            }
        }

        resume_state.hash = link_.hash;
        resume_state.file_size = link_.file_size;
        resume_state.part_size = kEd2kPartSize;
        Ed2kPeerClientConfig config;
        config.preverified_blocks = preverified;
        config.stop_requested = [&] { return cancelled() || writes.closed(); };
        config.on_block_verified = [&](uint32_t block) {
            output.flush();
            if (!output) {
                throw FileIOException("Failed to flush ED2K verified block");
            }
            if (std::find(resume_state.verified.begin(),
                          resume_state.verified.end(), block) ==
                resume_state.verified.end()) {
                resume_state.verified.push_back(block);
            }
            if (!save_resume_state(resume_path, resume_state)) {
                throw FileIOException("Failed to persist ED2K resume state");
            }
            Bytes verified_bytes = 0;
            for (const uint32_t verified : resume_state.verified) {
                const Bytes begin = static_cast<Bytes>(verified) * kEd2kPartSize;
                if (begin < link_.file_size) {
                    verified_bytes += std::min<Bytes>(
                        kEd2kPartSize, link_.file_size - begin);
                }
            }
            events.emit(TransferEventKind::Progress, verified_bytes,
                        link_.file_size);
        };

        for (const auto& source : sources) {
            if (cancelled() || writes.closed()) return;
            const auto result = ed2k_download_from_peer(
                source.address, source.port, link_.hash, link_.file_size,
                [&](uint64_t offset, const uint8_t* data, size_t length) {
                    if (cancelled() || writes.closed()) return false;
                    bool written = false;
                    if (!writes.write([&] {
                            output.seekp(static_cast<std::streamoff>(offset));
                            output.write(reinterpret_cast<const char*>(data),
                                         static_cast<std::streamsize>(length));
                            written = output.good();
                        })) return false;
                    return written;
                }, {}, nullptr, config);
            if (cancelled() || writes.closed()) return;
            if (result.ok) {
                output.flush();
                if (!output) throw FileIOException("Failed to flush ED2K output");
                output.close();
                std::array<uint8_t, 16> calculated_hash{};
                if (!verify_ed2k_file(partial_path, link_.file_size, link_.hash,
                                      calculated_hash)) {
                    std::error_code ec;
                    std::filesystem::remove(resume_path, ec);
                    throw DownloadFailedException(
                        "ED2K output failed final MD4 verification");
                }
                std::string commit_error;
                bool committed = false;
                if (!writes.write([&] {
                        committed = OutputCommitter::commit(
                            partial_path, parameters_.output_path, &commit_error);
                    })) return;
                if (!committed) {
                    throw FileIOException("Unable to publish ED2K output: " +
                                          commit_error);
                }
                VerificationInfo verification;
                verification.algorithm = "eD2K-MD4";
                verification.expected_hash = resume_hash_hex(link_.hash);
                verification.calculated_hash = resume_hash_hex(calculated_hash);
                verification.status = VerificationStatus::Passed;
                events.emit(TransferEventKind::Verification, link_.file_size,
                            link_.file_size, 0, {}, std::nullopt, std::nullopt,
                            std::nullopt, verification);
                events.emit(TransferEventKind::OutputReady, link_.file_size,
                            link_.file_size, 0, parameters_.output_path);
                if (events.emit(TransferEventKind::Completed, link_.file_size,
                                link_.file_size)) {
                    std::error_code ec;
                    std::filesystem::remove(resume_path, ec);
                    (void)OutputCommitter::complete(parameters_.output_path);
                }
                return;
            }
            last_error = result.error.empty() ? "peer session failed" : result.error;
        }
        if (output.is_open()) {
            output.flush();
            output.close();
        }

        if (!cancelled() && !writes.closed()) {
            for (const auto& url : link_.web_sources) {
                if (cancelled() || writes.closed()) return;
                const std::string web_output =
                    parameters_.output_path + ".falcon.web.tmp";
                struct WebTempCleanup {
                    std::string path;
                    ~WebTempCleanup() {
                        std::error_code ec;
                        std::filesystem::remove(path, ec);
                        std::filesystem::remove(path + ".falcon.tmp", ec);
                        std::filesystem::remove(path + ".falcon.commit", ec);
                    }
                } web_temp_cleanup{web_output};
                std::error_code cleanup_ec;
                std::filesystem::remove(web_output, cleanup_ec);
                std::filesystem::remove(web_output + ".falcon.tmp", cleanup_ec);
                std::filesystem::remove(web_output + ".falcon.commit", cleanup_ec);

                try {
                    if (!registry_) {
                        throw UnsupportedProtocolException(
                            "ED2K web-source registry is unavailable");
                    }
                    auto* handler = registry_->get_handler_for_url(url);
                    auto* provider = handler
                        ? dynamic_cast<ITransferSessionProvider*>(handler)
                        : nullptr;
                    if (!handler || !provider) {
                        throw UnsupportedProtocolException(
                            "ED2K web source has no TransferSession provider: " + url);
                    }

                    auto delegated = parameters_;
                    delegated.url = url;
                    delegated.output_path = web_output;
                    delegated.options.resume_enabled = false;
                    delegated.options.pull_multi_source = false;
                    delegated.options.max_connections = 1;
                    delegated.max_connections = 1;
                    delegated.file_info = handler->get_file_info(
                        url, delegated.options);
                    delegated.file_info.url = url;

                    auto web_session = provider->create_session(delegated);
                    if (!web_session) {
                        throw UnsupportedProtocolException(
                            "ED2K web source declined TransferSession execution: " + url);
                    }
                    Ed2kWebSourceEventBridge bridge(events, link_.file_size);
                    TransferEventEmitter web_events(parameters_.task,
                                                    parameters_.generation,
                                                    bridge);
                    web_session->run(web_events, writes, cancelled);
                    if (cancelled() || writes.closed()) return;
                    if (!bridge.completed()) {
                        last_error = url + ": " +
                            (bridge.error().empty() ? "download failed"
                                                    : bridge.error());
                        continue;
                    }

                    std::string detail;
                    std::array<uint8_t, 16> calculated_hash{};
                    if (!verify_web_source_content(web_output, link_.file_size,
                                                   link_.hash, detail,
                                                   &calculated_hash)) {
                        last_error = url + ": content mismatch (" + detail + ")";
                        continue;
                    }

                    std::string commit_error;
                    bool committed = false;
                    if (!writes.write([&] {
                            committed = OutputCommitter::commit(
                                web_output, parameters_.output_path,
                                &commit_error);
                        })) return;
                    if (!committed) {
                        last_error = url + ": unable to publish output: " +
                                     commit_error;
                        continue;
                    }

                    VerificationInfo verification;
                    verification.algorithm = "eD2K-MD4";
                    verification.expected_hash = resume_hash_hex(link_.hash);
                    verification.calculated_hash =
                        resume_hash_hex(calculated_hash);
                    verification.status = VerificationStatus::Passed;
                    events.emit(TransferEventKind::Verification,
                                link_.file_size, link_.file_size, 0, {},
                                std::nullopt, std::nullopt, std::nullopt,
                                verification);
                    events.emit(TransferEventKind::OutputReady, link_.file_size,
                                link_.file_size, 0, parameters_.output_path);
                    if (events.emit(TransferEventKind::Completed, link_.file_size,
                                    link_.file_size)) {
                        std::filesystem::remove(resume_path, cleanup_ec);
                        std::filesystem::remove(partial_path, cleanup_ec);
                        (void)OutputCommitter::complete(parameters_.output_path);
                    }
                    return;
                } catch (const std::exception& error) {
                    last_error = url + ": " + error.what();
                }
            }
        }
        if (!cancelled() && !writes.closed()) {
            throw NetworkException("ED2K transfer failed: " + last_error);
        }
    }

private:
    TransferSessionParameters parameters_;
    ED2KFileLink link_;
    ProtocolRegistry* registry_ = nullptr;
};

} // namespace

//==============================================================================
// ED2KHandler 实现
//==============================================================================

ED2KHandler::ED2KHandler() {
    FALCON_LOG_INFO("ED2K handler initialized");
}

std::unique_ptr<TransferSession> ED2KHandler::create_session(
    const TransferSessionParameters& parameters) {
    const auto link = parse_ed2k_file_link(parameters.url);
    ProtocolRegistry* registry = nullptr;
    {
        std::lock_guard<std::mutex> lock(registryMutex_);
        registry = registry_;
    }
    return std::make_unique<Ed2kPeerTransferSession>(parameters, link,
                                                     registry);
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
        // 转发取消到网页源委托的内层处理器，否则收口等待拖到网页下载
        // 自己跑完（影子面锁在 tasksMutex_ 释放后取，加锁序不变）
        {
            std::lock_guard<std::mutex> slock(ctx->shadowMutex);
            if (ctx->target && ctx->shadow) {
                ctx->target->cancel(ctx->shadow);
            }
        }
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
    } catch (const UnsupportedProtocolException&) {
        // 链接结构有效但类型/功能未实现时保留能力错误，不能伪装成格式错误。
        throw;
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
    std::shared_ptr<DownloadTask> shadow;
    IProtocolHandler* target = nullptr;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        auto it = activeTasks_.find(task->id());
        if (it == activeTasks_.end()) {
            return;
        }
        it->second->paused.store(true);
        // 加锁序：tasksMutex_ → shadowMutex（全插件保持一致）
        std::lock_guard<std::mutex> slock(it->second->shadowMutex);
        shadow = it->second->shadow;
        target = it->second->target;
    }
    // 暂停必须落到底层数据流：否则包装任务「暂停」而内层网页下载仍在跑
    if (target && shadow) {
        target->pause(shadow);
    }
    FALCON_LOG_DEBUG("ED2K download paused: {}", task->id());
}

void ED2KHandler::resume(DownloadTask::Ptr task, IEventListener* listener) {
    std::shared_ptr<DownloadTask> shadow;
    IProtocolHandler* target = nullptr;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        auto it = activeTasks_.find(task->id());
        if (it == activeTasks_.end()) {
            return;
        }
        it->second->paused.store(false);
        it->second->listener = listener;
        std::lock_guard<std::mutex> slock(it->second->shadowMutex);
        shadow = it->second->shadow;
        target = it->second->target;
    }
    if (target && shadow) {
        target->resume(shadow, listener);
    }
    FALCON_LOG_DEBUG("ED2K download resumed: {}", task->id());
}

void ED2KHandler::cancel(DownloadTask::Ptr task) {
    std::shared_ptr<TaskContext> ctx;
    std::shared_ptr<DownloadTask> shadow;
    IProtocolHandler* target = nullptr;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        auto it = activeTasks_.find(task->id());
        if (it != activeTasks_.end()) {
            it->second->cancelled.store(true);
            it->second->running.store(false);
            ctx = it->second;
            // 加锁序：tasksMutex_ → shadowMutex（全插件保持一致）
            std::lock_guard<std::mutex> slock(ctx->shadowMutex);
            shadow = ctx->shadow;
            target = ctx->target;
        }
    }
    if (ctx == nullptr) {
        return;
    }

    // 转发取消到内层委托：否则收口等待拖到网页下载自己跑完
    if (target && shadow) {
        target->cancel(shadow);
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

    // 显式 peer 源只走 eD2K peer 传输（握手/排队/块传输，ED2K-002/003）
    if (!fileInfo.sources.empty()) {
        downloadFromSources(ctx);
    }

    // 网页源（|s=http(s)://…|，ED2K-006）：peer 源未完成任务时经注册表
    // 委托对应处理器下载，并按「字节数 + 文件 MD4」校验内容一致性
    if (!fileInfo.web_sources.empty() && !ctx->cancelled.load() &&
        ctx->task->status() != TaskStatus::Completed) {
        downloadFromWebSources(ctx);
    }

    // 链接无任何显式源（ED2K-004/005）：经进程级服务器表与 Kad 节点表
    // 按文件哈希查源，发现节点后接显式源下载路径
    if (fileInfo.sources.empty() && fileInfo.web_sources.empty() &&
        !ctx->cancelled.load() &&
        ctx->task->status() != TaskStatus::Completed) {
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

    // 续传状态边车（ED2K-007）：与任务哈希/大小/分块边界一致、且盘上
    // 部分文件覆盖到最高已验块末尾才采用——否则回退全新下载
    const std::string resume_path =
        ctx->task->output_path() + ".falcon.ed2k";
    Ed2kResumeState resume_state;
    std::vector<uint32_t> preverified;
    if (load_resume_state(resume_path, resume_state) &&
        resume_state.hash == fileInfo.hash &&
        resume_state.file_size == fileInfo.filesize &&
        resume_state.part_size == kEd2kPartSize) {
        uint64_t needed_end = 0;
        for (const uint32_t block : resume_state.verified) {
            const uint64_t start =
                static_cast<uint64_t>(block) * kEd2kPartSize;
            needed_end = std::max(needed_end,
                                  std::min(start + kEd2kPartSize,
                                           fileInfo.filesize));
        }
        std::error_code size_ec;
        const auto have =
            std::filesystem::file_size(ctx->task->output_path(), size_ec);
        if (!size_ec && have >= needed_end) {
            preverified = resume_state.verified;
            FALCON_LOG_INFO(
                "ED2K resume state adopted: {} verified block(s), partial "
                "file {} bytes",
                preverified.size(), static_cast<uint64_t>(have));
        } else {
            FALCON_LOG_WARN(
                "ED2K resume state discarded: partial file missing or "
                "shorter than verified range");
        }
    }

    // 显式 peer 源走 eD2K peer 会话（握手/排队/块传输，ED2K-002）；
    // 输出文件由 sink 在本线程独占定位写，HTTP 委托面不再介入 peer 源。
    // 续传保留既有部分数据（块按绝对 offset 定位写），全新下载截断重建
    std::fstream out(
        ctx->task->output_path(),
        std::ios::binary | std::ios::out |
            (preverified.empty() ? std::ios::trunc : std::ios::in));
    if (!out) {
        ctx->task->set_status(TaskStatus::Failed);
        ctx->task->set_error("cannot open output file: " +
                             ctx->task->output_path());
        return;
    }

    Ed2kPeerClientConfig peer_config;
    peer_config.preverified_blocks = preverified;
    // 分块验过即：先 flush 落盘再重写边车（数据先于状态——重启后边车
    // 声称的块必须真在盘上）
    peer_config.on_block_verified = [&out, &resume_state, &resume_path,
                                     &fileInfo](uint32_t block) {
        out.flush();
        resume_state.hash = fileInfo.hash;
        resume_state.file_size = fileInfo.filesize;
        resume_state.part_size = kEd2kPartSize;
        if (std::find(resume_state.verified.begin(),
                      resume_state.verified.end(),
                      block) == resume_state.verified.end()) {
            resume_state.verified.push_back(block);
        }
        if (!save_resume_state(resume_path, resume_state)) {
            FALCON_LOG_WARN("ED2K resume state save failed: {}", resume_path);
        }
    };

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
            &ctx->cancelled, peer_config);
        if (result.ok && !ctx->cancelled.load()) {
            out.flush();
            if (!out) {
                ctx->task->set_status(TaskStatus::Failed);
                ctx->task->set_error("flush failed on output file");
                return;
            }
            std::error_code rm_ec;
            std::filesystem::remove(resume_path, rm_ec);  // 完成即清边车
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
    // 网页源是 peer 失败后的兜底路径，不能先把父任务置为 Failed，
    // 否则后续成功的网页委托无法把终态恢复为 Completed。
    if (!last_error.empty() && !ctx->cancelled.load() &&
        fileInfo.web_sources.empty()) {
        ctx->task->set_status(TaskStatus::Failed);
        ctx->task->set_error("ED2K peer download failed: " + last_error);
    }
}

void ED2KHandler::downloadFromWebSources(std::shared_ptr<TaskContext> ctx) {
    auto& fileInfo = ctx->fileInfo;

    FALCON_LOG_INFO("Trying {} ED2K web sources (delegated download + "
                    "size/MD4 validation)",
                    fileInfo.web_sources.size());

    std::string failures;
    for (const auto& url : fileInfo.web_sources) {
        if (ctx->cancelled.load()) {
            return;
        }

        IProtocolHandler* targetHandler = nullptr;
        {
            std::lock_guard<std::mutex> lock(registryMutex_);
            if (!registry_) {
                FALCON_LOG_ERROR(
                    "ProtocolRegistry not set for ED2K handler");
                failures += "protocol registry not set; ";
                break;  // 无注册表时逐 URL 结果相同
            }
            targetHandler = registry_->get_handler_for_url(url);
        }
        if (targetHandler == nullptr) {
            failures += "no handler for " + url + "; ";
            continue;
        }

        FALCON_LOG_INFO("Delegating ED2K web source to {} handler: {}",
                        targetHandler->protocol_name(), url);

        // 影子任务：同 id / 同 options / 同落盘路径，仅 URL 换成网页源
        // URL。底层处理器一律读 task->url()，把 ed2k 链接原样递下去只会
        // 得到 "Invalid URL: ed2k://..."（与 thunder/metalink 委托同型）
        auto shadow = std::make_shared<DownloadTask>(
            ctx->task->id(), url, ctx->task->options());
        shadow->set_output_path(ctx->task->output_path());

        ED2KWebDelegateListener firewall(ctx->task->id(), ctx->listener);
        shadow->set_listener(&firewall);
        {
            std::lock_guard<std::mutex> lock(ctx->shadowMutex);
            ctx->shadow = shadow;
            ctx->target = targetHandler;
        }

        try {
            detail::run_legacy_session(targetHandler, shadow);
        } catch (const std::exception& e) {
            FALCON_LOG_ERROR("ED2K web source download threw: {}", e.what());
            failures += url + ": " + e.what() + "; ";
        }

        {
            std::lock_guard<std::mutex> lock(ctx->shadowMutex);
            ctx->shadow.reset();
            ctx->target = nullptr;
        }

        // pause/cancel 可能在委托期间翻转了父任务状态：不覆盖终态
        if (ctx->cancelled.load() ||
            ctx->task->status() == TaskStatus::Paused ||
            ctx->task->status() == TaskStatus::Cancelled) {
            return;
        }

        if (shadow->status() == TaskStatus::Completed) {
            std::string detail;
            if (verify_web_source_content(shadow->output_path(),
                                          fileInfo.filesize, fileInfo.hash,
                                          detail)) {
                FALCON_LOG_INFO(
                    "ED2K web source validated: {} bytes from {}", url,
                    fileInfo.filesize);
                ctx->task->set_status(TaskStatus::Completed);
                return;
            }
            failures += url + ": content mismatch (" + detail + "); ";
            FALCON_LOG_WARN("ED2K web source content mismatch: {} ({})",
                            url, detail);
            continue;
        }
        failures += url + ": " +
                    (shadow->error_message().empty()
                         ? "download failed"
                         : shadow->error_message()) +
                    "; ";
    }

    // 取消收口：任务状态已由取消路径落 Cancelled，不得翻成 Failed
    if (ctx->cancelled.load()) {
        return;
    }
    ctx->task->set_status(TaskStatus::Failed);
    ctx->task->set_error("ED2K web source(s) failed: " + failures);
}

//==============================================================================
// Factory function
//==============================================================================

std::unique_ptr<IProtocolHandler> create_ed2k_handler() {
    return std::make_unique<ED2KHandler>();
}

} // namespace protocols
} // namespace falcon
