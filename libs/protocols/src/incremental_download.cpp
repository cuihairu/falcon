/**
 * @file incremental_download.cpp
 * @brief 增量下载功能实现
 * @author Falcon Team
 * @date 2025-12-27
 */

#include <falcon/protocols/incremental_download.hpp>
#include <falcon/detail/injection.hpp>
#include <falcon/logger.hpp>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <iomanip>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <limits>
#include <system_error>
#include <unordered_map>

#ifdef FALCON_USE_CURL
#include <curl/curl.h>
#endif

#if defined(FALCON_USE_OPENSSL) || defined(FALCON_HAS_OPENSSL)
#include <openssl/sha.h>
#include <openssl/evp.h>
#endif

namespace falcon {

namespace {

#ifdef FALCON_USE_CURL
std::size_t curl_write_string_cb(char* ptr, std::size_t size, std::size_t nmemb,
                                 void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}
#endif

/// 十六进制串校验（偶数长度 + 全部为十六进制字符）
bool is_hex_string(const std::string& s) {
    if (s.empty() || (s.size() % 2) != 0) {
        return false;
    }
    return std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return std::isxdigit(c) != 0;
    });
}

/// 去除行尾 \r 与首尾空白
std::string trim_line(const std::string& line) {
    std::size_t begin = 0;
    std::size_t end = line.size();
    while (end > begin && (line[end - 1] == '\r' || line[end - 1] == ' ' ||
                           line[end - 1] == '\t')) {
        --end;
    }
    while (begin < end && (line[begin] == ' ' || line[begin] == '\t')) {
        ++begin;
    }
    return line.substr(begin, end - begin);
}

/// ASCII 小写化
std::string to_lower_copy(std::string s) {
    for (auto& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string temporary_suffix() {
    static std::atomic<uint64_t> sequence{0};
    const auto timestamp = std::chrono::steady_clock::now()
                               .time_since_epoch()
                               .count();
    return ".falcon-" + std::to_string(timestamp) + "-" +
           std::to_string(sequence.fetch_add(1, std::memory_order_relaxed));
}

/// 解析元数据行 "# key: value"（key 小写化；'#' 前缀与空白被剥离）
bool parse_metadata_line(const std::string& line, std::string& key, std::string& value) {
    std::size_t begin = 0;
    if (begin < line.size() && line[begin] == '#') {
        ++begin;
    }
    while (begin < line.size() && (line[begin] == ' ' || line[begin] == '\t')) {
        ++begin;
    }

    const auto colon = line.find(':', begin);
    if (colon == std::string::npos) {
        return false;
    }
    key = to_lower_copy(line.substr(begin, colon - begin));
    value = trim_line(line.substr(colon + 1));
    return !key.empty();
}

} // namespace


// ============================================================================
// IncrementalDownloader 实现
// ============================================================================

IncrementalDownloader::IncrementalDownloader() {
}

IncrementalDownloader::~IncrementalDownloader() {
}

// RollingChecksum：Adler 风格滚动弱校验和（rsync 块匹配第一关）。a 是窗口内
// 字节和，b 是逐字节前缀和之和，两者按 uint32 累加；窗口右滑一格只需用出界
// 字节与新进字节重算，无需重扫整个窗口。
void RollingChecksum::init(const uint8_t* data, uint32_t len) {
    a_ = 0;
    b_ = 0;
    window_ = len;
    for (uint32_t i = 0; i < len; ++i) {
        a_ += data[i];
        b_ += a_;
    }
}

void RollingChecksum::roll(uint8_t out, uint8_t in) {
    a_ = a_ - static_cast<uint32_t>(out) + static_cast<uint32_t>(in);
    b_ = b_ - static_cast<uint32_t>(window_) * static_cast<uint32_t>(out) + a_;
}

uint32_t RollingChecksum::value() const {
    return (a_ & 0xFFFFu) | ((b_ & 0xFFFFu) << 16);
}

//==============================================================================
// 哈希列表序列化 / 解析
//==============================================================================

std::string IncrementalDownloader::serializeHashList(
    const std::vector<ChunkInfo>& chunks,
    uint64_t chunkSize,
    const std::string& algorithm,
    uint64_t fileSize,
    const std::string& fileHash) {
    std::ostringstream ss;
    ss << "# falcon-hash-list v1\n";
    ss << "# chunkSize: " << chunkSize << "\n";
    ss << "# algorithm: " << algorithm << "\n";
    ss << "# fileSize: " << fileSize << "\n";
    ss << "# chunks: " << chunks.size() << "\n";
    if (!fileHash.empty()) {
        ss << "# fileHash: " << fileHash << "\n";
    }
    for (const auto& chunk : chunks) {
        ss << chunk.hash << "\n";
    }
    return ss.str();
}

bool IncrementalDownloader::parseHashListEx(
    const std::string& text,
    uint64_t defaultChunkSize,
    const std::string& defaultAlgorithm,
    HashListData& out) {
    out = HashListData{};

    uint64_t chunk_size = defaultChunkSize;
    uint64_t file_size = 0;
    bool has_file_size = false;
    uint64_t expected_chunks = 0;
    std::string file_hash;
    std::vector<std::string> hashes;

    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        const std::string trimmed = trim_line(line);
        if (trimmed.empty()) {
            continue;
        }

        if (trimmed[0] == '#') {
            std::string key;
            std::string value;
            if (!parse_metadata_line(trimmed, key, value)) {
                continue;  // 注释行
            }
            try {
                if (key == "chunksize") {
                    const uint64_t v = std::stoull(value);
                    if (v > 0) chunk_size = v;
                } else if (key == "algorithm") {
                    // 调用方的 defaultAlgorithm 是期望算法（与本地计算一致），
                    // 列表声明了不同算法则两者不可比较
                    if (!value.empty() &&
                        to_lower_copy(value) != to_lower_copy(defaultAlgorithm)) {
                        return false;
                    }
                } else if (key == "filesize") {
                    file_size = std::stoull(value);
                    has_file_size = true;
                } else if (key == "chunks") {
                    expected_chunks = std::stoull(value);
                } else if (key == "filehash") {
                    // 整文件哈希用于下载后的端到端校验，格式非法则列表无效
                    if (!is_hex_string(value)) {
                        return false;
                    }
                    file_hash = to_lower_copy(value);
                }
            } catch (const std::exception&) {
                return false;  // 元数据数值非法 → 列表无效
            }
            continue;
        }

        // 哈希行：严格校验，任何非法行都使整个列表无效
        if (!is_hex_string(trimmed)) {
            return false;
        }
        hashes.push_back(trimmed);
    }

    if (hashes.empty()) {
        return false;
    }
    if (expected_chunks > 0 && hashes.size() != expected_chunks) {
        return false;
    }
    if (chunk_size == 0) {
        return false;
    }

    std::vector<ChunkInfo> chunks;
    chunks.reserve(hashes.size());
    for (std::size_t i = 0; i < hashes.size(); ++i) {
        ChunkInfo info;
        info.offset = static_cast<uint64_t>(i) * chunk_size;
        info.size = chunk_size;
        // 最后一块按实际文件大小收缩（元数据提供 fileSize 时）
        if (has_file_size && file_size > info.offset) {
            info.size = std::min(chunk_size, file_size - info.offset);
        }
        info.hash = hashes[i];
        info.changed = false;
        chunks.push_back(std::move(info));
    }

    out.chunks = std::move(chunks);
    out.fileHash = std::move(file_hash);
    return true;
}

std::vector<ChunkInfo> IncrementalDownloader::parseHashList(
    const std::string& text,
    uint64_t defaultChunkSize,
    const std::string& defaultAlgorithm) {
    HashListData data;
    if (!parseHashListEx(text, defaultChunkSize, defaultAlgorithm, data)) {
        return {};
    }
    return std::move(data.chunks);
}

std::string IncrementalDownloader::calculateHash(const std::string& data,
                                                 const std::string& algorithm) {
#if defined(FALCON_USE_OPENSSL) || defined(FALCON_HAS_OPENSSL)
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    const EVP_MD* md = EVP_get_digestbyname(algorithm.c_str());

    if (!ctx || !md) {
        EVP_MD_CTX_free(ctx);
        return "";
    }

    if ((::falcon::detail::inject_failure(
             ::falcon::detail::InjectPoint::IncrementalHashInit) ||
         EVP_DigestInit_ex(ctx, md, nullptr) != 1)) {
        EVP_MD_CTX_free(ctx);
        return "";
    }

    if ((::falcon::detail::inject_failure(
             ::falcon::detail::InjectPoint::IncrementalHashUpdate) ||
         EVP_DigestUpdate(ctx, data.c_str(), data.size()) != 1)) {
        EVP_MD_CTX_free(ctx);
        return "";
    }

    unsigned char hash[EVP_MAX_MD_SIZE];
    unsigned int hashLen = 0;

    if ((::falcon::detail::inject_failure(
             ::falcon::detail::InjectPoint::IncrementalHashFinal) ||
         EVP_DigestFinal_ex(ctx, hash, &hashLen) != 1)) {
        EVP_MD_CTX_free(ctx);
        return "";
    }

    EVP_MD_CTX_free(ctx);

    // 转换为十六进制字符串
    std::ostringstream ss;
    ss << std::hex << std::setfill('0');
    for (unsigned int i = 0; i < hashLen; ++i) {
        ss << std::setw(2) << static_cast<int>(hash[i]);
    }

    return ss.str();
#else
    (void)algorithm;
    (void)data;
    FALCON_LOG_ERROR("Incremental hashing requires OpenSSL; refusing to emit an invalid digest");
    return {};
#endif
}

std::vector<ChunkInfo> IncrementalDownloader::calculateChunkHashes(
    const std::string& filePath,
    uint64_t chunkSize,
    const std::string& algorithm) {

    std::vector<ChunkInfo> chunks;

    std::ifstream file(filePath, std::ios::binary);
    if (!file.is_open()) {
        FALCON_LOG_ERROR("Failed to open file: {}", filePath);
        return chunks;
    }

    file.seekg(0, std::ios::end);
    const auto end_pos = file.tellg();
    uint64_t fileSize = end_pos >= 0 ? static_cast<uint64_t>(end_pos) : 0;
    file.seekg(0, std::ios::beg);

    uint64_t offset = 0;
    uint64_t remaining = fileSize;

    while (remaining > 0) {
        uint64_t currentChunkSize = std::min(chunkSize, remaining);
        std::vector<char> buffer(currentChunkSize);

        file.read(buffer.data(), static_cast<std::streamsize>(currentChunkSize));
        if (!file) {
            FALCON_LOG_ERROR("Error reading file at offset {}", offset);
            break;
        }

        std::string chunkData(buffer.data(), currentChunkSize);
        std::string hash = calculateHash(chunkData, algorithm);
        if (hash.empty()) {
            FALCON_LOG_ERROR("Failed to hash file chunk at offset {}", offset);
            return {};
        }

        ChunkInfo info;
        info.offset = offset;
        info.size = currentChunkSize;
        info.hash = hash;
        info.changed = false;

        chunks.push_back(info);

        offset += currentChunkSize;
        remaining -= currentChunkSize;
    }

    file.close();

    FALCON_LOG_INFO("Calculated {} chunks for file {}", chunks.size(), filePath);
    return chunks;
}

IncrementalDownloader::HashListData IncrementalDownloader::downloadRemoteHashList(
    const std::string& url,
    uint64_t chunkSize,
    const std::string& algorithm) {

#ifdef FALCON_USE_CURL
    // 哈希列表 URL 约定：<file url>.falconhash
    const std::string list_url = url + ".falconhash";
    std::string text;
    if (!http_get(list_url, text)) {
        FALCON_LOG_WARN("Failed to download hash list: {}", list_url);
        return {};
    }

    HashListData list;
    if (!parseHashListEx(text, chunkSize, algorithm, list)) {
        FALCON_LOG_WARN("Invalid or mismatching hash list: {}", list_url);
        return {};
    }
    return list;
#else
    (void)url;
    (void)chunkSize;
    (void)algorithm;
    FALCON_LOG_WARN("Remote hash list download requires libcurl (FALCON_USE_CURL)");
    return {};
#endif
}

bool IncrementalDownloader::http_get(const std::string& url, std::string& out) {
#ifdef FALCON_USE_CURL
    // 注入命中时短路真实创建，避免已创建句柄在失败路径泄漏
    CURL* curl = ::falcon::detail::inject_failure(
                     ::falcon::detail::InjectPoint::CurlEasyInit)
                     ? nullptr
                     : curl_easy_init();
    if (!curl) {
        return false;
    }

    out.clear();
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_string_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    // 增量比较不应长时间挂起：连接与总时长兜底
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 60L);

    const CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        FALCON_LOG_WARN("HTTP GET failed: {} ({})", url, curl_easy_strerror(res));
        return false;
    }
    return !out.empty() || res == CURLE_OK;
#else
    (void)url;
    (void)out;
    FALCON_LOG_WARN("HTTP support requires libcurl (FALCON_USE_CURL)");
    return false;
#endif
}

std::vector<ChunkInfo> IncrementalDownloader::compareHashLists(
    const std::vector<ChunkInfo>& local,
    const std::vector<ChunkInfo>& remote) {

    std::vector<ChunkInfo> diff;

    // 假设本地和远程的分块是对齐的
    for (size_t i = 0; i < remote.size(); ++i) {
        ChunkInfo info = remote[i];

        if (i < local.size()) {
            info.changed = (local[i].hash != remote[i].hash);
        } else {
            info.changed = true;  // 远程有新分块
        }

        diff.push_back(info);
    }

    return diff;
}

FileDiff IncrementalDownloader::compare(const std::string& localPath,
                                       const std::string& remoteUrl,
                                       const Options& options) {
    FileDiff diff;
    diff.localPath = localPath;
    diff.remotePath = remoteUrl;
    diff.localSize = 0;
    diff.remoteSize = 0;
    diff.totalChanged = 0;
    diff.ratio = 0.0;
    diff.hashAlgorithm = options.hashAlgorithm;
    diff.verifyDownload = options.verifyDownload;

    // 获取本地文件大小
    std::ifstream localFile(localPath, std::ios::binary | std::ios::ate);
    if (localFile.is_open()) {
        const auto end_pos = localFile.tellg();
        diff.localSize = end_pos >= 0 ? static_cast<uint64_t>(end_pos) : 0;
        localFile.close();
    }

    // 计算本地文件哈希列表
    auto localChunks = calculateChunkHashes(localPath, options.chunkSize,
                                            options.hashAlgorithm);

    // 下载远程文件哈希列表
    auto remoteList = downloadRemoteHashList(remoteUrl, options.chunkSize,
                                             options.hashAlgorithm);

    if (remoteList.chunks.empty()) {
        FALCON_LOG_WARN("Failed to get remote hash list, falling back to full download");
        diff.chunks = std::move(remoteList.chunks);
        return diff;
    }

    // 计算远程文件大小
    for (const auto& chunk : remoteList.chunks) {
        diff.remoteSize += chunk.size;
    }

    // 比较哈希列表
    diff.chunks = compareHashLists(localChunks, remoteList.chunks);
    diff.fileHash = std::move(remoteList.fileHash);

    // 计算变化统计
    for (const auto& chunk : diff.chunks) {
        if (chunk.changed) {
            diff.totalChanged += chunk.size;
        }
    }

    diff.ratio = diff.remoteSize > 0 ?
        static_cast<double>(diff.totalChanged) / static_cast<double>(diff.remoteSize) : 0.0;

    FALCON_LOG_INFO("File comparison complete: {} local, {} remote, {} changed ({:.1f}%)",
                   diff.localSize, diff.remoteSize, diff.totalChanged,
                   diff.ratio * 100);

    return diff;
}

std::vector<uint8_t> IncrementalDownloader::downloadRange(
    const std::string& url,
    uint64_t offset,
    uint64_t size) {

#ifdef FALCON_USE_CURL
    if (size == 0) {
        return {};
    }

    // 注入命中时短路真实创建，避免已创建句柄在失败路径泄漏
    CURL* curl = ::falcon::detail::inject_failure(
                     ::falcon::detail::InjectPoint::CurlEasyInit)
                     ? nullptr
                     : curl_easy_init();
    if (!curl) {
        return {};
    }

    // CURLOPT_RANGE 的值是 Range 头的字节范围（curl 自动添加 "Range: " 前缀）
    const std::string range =
        std::to_string(offset) + "-" + std::to_string(offset + size - 1);
    std::string out;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_RANGE, range.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_string_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);

    const CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        FALCON_LOG_WARN("Range download failed: {} [{}] ({})",
                        url, range, curl_easy_strerror(res));
        return {};
    }
    if (out.size() != size) {
        FALCON_LOG_WARN("Range download size mismatch: {} [{}] expected {} got {}",
                        url, range, size, out.size());
        return {};
    }

    return std::vector<uint8_t>(out.begin(), out.end());
#else
    // 无 libcurl 时无法发起 HTTP 请求
    (void)url;
    (void)offset;
    (void)size;

    FALCON_LOG_WARN("Range download requires libcurl (FALCON_USE_CURL)");
    return {};
#endif
}

bool IncrementalDownloader::downloadChanged(const FileDiff& diff,
                                           const std::string& outputPath,
                                           ProgressCallback callback) {
    FALCON_LOG_INFO("Downloading changed parts: {} bytes of {} total",
                   diff.totalChanged, diff.remoteSize);

    if (diff.remoteSize > static_cast<uint64_t>(
                              std::numeric_limits<std::size_t>::max()) ||
        diff.remoteSize > static_cast<uint64_t>(
                              std::numeric_limits<std::streamsize>::max())) {
        FALCON_LOG_ERROR("Incremental output is too large: {} bytes", diff.remoteSize);
        return false;
    }

    // 成品写入独立缓冲，绝不就地改写本地读入的缓冲：rsync 计划中未变化段的
    // 本地源偏移可能与输出位置不同（远端插入/删除造成错位），交换顺序的匹配
    // 会让「段 A 的搬运目标 == 段 B 的搬运源」，就地写会先毁掉尚未读取的数据
    std::vector<uint8_t> output(static_cast<size_t>(diff.remoteSize), 0);

    // 是否存在「本地源与输出位置不同」的未变化段（rsync 计划专有形态）
    bool divergent_copy = false;
    for (const auto& chunk : diff.chunks) {
        if (!chunk.changed && chunk.localOffset != ChunkInfo::kLocalOffsetAuto &&
            chunk.localOffset != chunk.offset) {
            divergent_copy = true;
            break;
        }
    }

    // 读取本地文件：v1 分块布局下本地位置与输出位置相同，只读前 remoteSize
    // 字节即可；rsync 计划中未变化段的本地源可能越出 remoteSize，需读到末尾
    std::vector<uint8_t> localData;
    std::ifstream inFile(diff.localPath, std::ios::binary);
    if (inFile.is_open()) {
        inFile.seekg(0, std::ios::end);
        // tellg 对不可定位流（如目录）返回 -1——按 0 处理，与 planRsync
        // 同一守卫，避免负值回绕成天文数字的缓冲分配
        const auto end_pos = inFile.tellg();
        const uint64_t localSize = end_pos >= 0 ? static_cast<uint64_t>(end_pos) : 0;
        inFile.seekg(0, std::ios::beg);
        const uint64_t readLimit =
            divergent_copy ? localSize : std::min(localSize, diff.remoteSize);
        if (readLimit > static_cast<uint64_t>(
                            std::numeric_limits<std::size_t>::max()) ||
            readLimit > static_cast<uint64_t>(
                            std::numeric_limits<std::streamsize>::max())) {
            FALCON_LOG_ERROR("Incremental source is too large: {} bytes", readLimit);
            return false;
        }
        if (readLimit > 0) {
            localData.resize(static_cast<size_t>(readLimit));
            inFile.read(reinterpret_cast<char*>(localData.data()),
                        static_cast<std::streamsize>(readLimit));
            const uint64_t got = static_cast<uint64_t>(inFile.gcount());
            if (got < readLimit) {
                localData.resize(static_cast<size_t>(got));
            }
        }
    }
    inFile.close();

    uint64_t coveredBytes = 0;
    for (const auto& chunk : diff.chunks) {
        if (chunk.size == 0 || chunk.offset != coveredBytes ||
            chunk.offset > diff.remoteSize ||
            chunk.size > diff.remoteSize - chunk.offset) {
            FALCON_LOG_ERROR("Invalid incremental chunk layout at offset {}",
                             chunk.offset);
            return false;
        }
        coveredBytes += chunk.size;
        if (chunk.changed) {
            continue;
        }

        const uint64_t sourceOffset =
            chunk.localOffset == ChunkInfo::kLocalOffsetAuto
                ? chunk.offset
                : chunk.localOffset;
        if (sourceOffset > localData.size() ||
            chunk.size > localData.size() - sourceOffset) {
            FALCON_LOG_ERROR("Local copy range out of bounds at offset {}",
                             sourceOffset);
            return false;
        }

        const auto* source = localData.data() + sourceOffset;
        if (!diff.hashAlgorithm.empty() && !chunk.hash.empty()) {
            const std::string data(reinterpret_cast<const char*>(source),
                                   static_cast<std::size_t>(chunk.size));
            if (calculateHash(data, diff.hashAlgorithm) != chunk.hash) {
                FALCON_LOG_ERROR("Local chunk changed since comparison at offset {}",
                                 chunk.offset);
                return false;
            }
        }

        std::memcpy(output.data() + chunk.offset, source,
                    static_cast<std::size_t>(chunk.size));
    }
    if (coveredBytes != diff.remoteSize) {
        FALCON_LOG_ERROR("Incremental chunks do not cover the target file");
        return false;
    }

    // 下载变化的部分
    uint64_t downloaded = 0;

    for (const auto& chunk : diff.chunks) {
        // 零尺寸分块无可下载内容，跳过（也避免 data.data()==nullptr 的
        // 零长度 memcpy——UBSan nonnull 检查下的未定义行为）
        if (chunk.changed && chunk.size > 0) {
            auto data = downloadRange(diff.remotePath, chunk.offset, chunk.size);
            if (data.size() != chunk.size) {
                FALCON_LOG_ERROR("Failed to download chunk at offset {}", chunk.offset);
                return false;
            }

            // 分块哈希校验：哈希可用即启用（保护增量机制自身的完整性；
            // verifyDownload 只门控最后的整文件校验）
            if (!diff.hashAlgorithm.empty() && !chunk.hash.empty()) {
                const std::string chunk_data(reinterpret_cast<const char*>(data.data()),
                                             data.size());
                if (calculateHash(chunk_data, diff.hashAlgorithm) != chunk.hash) {
                    FALCON_LOG_ERROR("Chunk hash mismatch at offset {}", chunk.offset);
                    return false;
                }
            }

            // 写入到对应位置
            std::memcpy(output.data() + chunk.offset, data.data(), data.size());

            downloaded += data.size();

            if (callback) {
                callback(downloaded, diff.totalChanged);
            }
        }
    }

    const std::filesystem::path target(outputPath);
    const std::string suffix = temporary_suffix();
    const std::filesystem::path temporary = target.string() + suffix + ".tmp";
    const std::filesystem::path backup = target.string() + suffix + ".bak";
    std::ofstream outFile(temporary, std::ios::binary | std::ios::trunc);
    if (!outFile.is_open()) {
        FALCON_LOG_ERROR("Failed to create temporary output file: {}",
                         temporary.string());
        return false;
    }

    if (!output.empty()) {
        outFile.write(reinterpret_cast<const char*>(output.data()),
                      static_cast<std::streamsize>(diff.remoteSize));
    }
    outFile.flush();
    if (!outFile) {
        outFile.close();
        std::error_code cleanupError;
        std::filesystem::remove(temporary, cleanupError);
        FALCON_LOG_ERROR("Failed to write temporary output file: {}",
                         temporary.string());
        return false;
    }
    outFile.close();

    // 端到端整文件校验：分块校验只覆盖变化部分，未变化的本地区域
    // 在比较与下载之间可能被修改（成品 = 本地区域 + 下载块，任何一侧
    // 损坏都应拦在发布前）；不匹配绝不把损坏成品当成功留下
    if (diff.verifyDownload && !diff.fileHash.empty()) {
        if (!verifyFile(temporary.string(), diff.fileHash)) {
            FALCON_LOG_ERROR("Incremental output failed verification: {}",
                             temporary.string());
            std::error_code cleanupError;
            std::filesystem::remove(temporary, cleanupError);
            return false;
        }
    }

    std::error_code ec;
    const bool targetExists = std::filesystem::exists(target, ec) && !ec;
    if (ec) {
        std::filesystem::remove(temporary, ec);
        FALCON_LOG_ERROR("Failed to inspect output path: {}", outputPath);
        return false;
    }
    if (targetExists) {
        const bool regularFile = std::filesystem::is_regular_file(target, ec);
        if (ec || !regularFile) {
            std::error_code cleanupError;
            std::filesystem::remove(temporary, cleanupError);
            FALCON_LOG_ERROR("Output path is not a regular file: {}", outputPath);
            return false;
        }
        std::filesystem::rename(target, backup, ec);
        if (ec) {
            std::filesystem::remove(temporary, ec);
            FALCON_LOG_ERROR("Failed to preserve existing output: {}", outputPath);
            return false;
        }
    }
    std::filesystem::rename(temporary, target, ec);
    if (ec) {
        if (targetExists) {
            std::error_code restoreError;
            std::filesystem::rename(backup, target, restoreError);
        }
        std::error_code cleanupError;
        std::filesystem::remove(temporary, cleanupError);
        FALCON_LOG_ERROR("Failed to publish incremental output: {}", outputPath);
        return false;
    }
    if (targetExists) {
        std::filesystem::remove(backup, ec);
    }

    FALCON_LOG_INFO("Incremental download completed: {}", outputPath);
    return true;
}


} // namespace falcon
