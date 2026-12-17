/**
 * @file file_hash.cpp
 * @brief 文件哈希校验实现
 * @author Falcon Team
 * @date 2025-12-25
 */

#include <falcon/protocols/file_hash.hpp>
#include <falcon/detail/injection.hpp>
#include <falcon/logger.hpp>

#include <fstream>
#include <sstream>
#include <iomanip>
#include <cstring>
#include <functional>
#include <algorithm>
#include <filesystem>

// OpenSSL 3.0 使用 EVP API 替代弃用的低级函数
#if defined(FALCON_USE_OPENSSL) || defined(FALCON_HAS_OPENSSL)
#include <openssl/evp.h>
#endif

namespace falcon {

//==============================================================================
// FileHasher 实现
//==============================================================================

std::string FileHasher::calculate(const std::string& file_path,
                                   HashAlgorithm algorithm) {
#if !defined(FALCON_USE_OPENSSL) && !defined(FALCON_HAS_OPENSSL)
    (void)file_path;
    (void)algorithm;
    FALCON_LOG_ERROR_STREAM("File hashing requires OpenSSL; no digest was produced");
    return {};
#else
    std::ifstream file(file_path, std::ios::binary);
    if (!file) {
        FALCON_LOG_ERROR_STREAM("无法打开文件: " << file_path);
        return "";
    }

    constexpr std::size_t BUFFER_SIZE = 8192;
    char buffer[BUFFER_SIZE];
    std::vector<unsigned char> hash_result;
    std::vector<unsigned char> data;

    // 首先读取整个文件到内存（对于大文件应该使用流式处理）
    file.seekg(0, std::ios::end);
    auto file_size = file.tellg();
    file.seekg(0, std::ios::beg);

    if (file_size > 100 * 1024 * 1024) {  // > 100MB 警告
        FALCON_LOG_WARN_STREAM("大文件哈希计算可能较慢: " << file_path);
    }

    while (file.read(buffer, BUFFER_SIZE)) {
        data.insert(data.end(), buffer, buffer + file.gcount());
    }
    if (file.gcount() > 0) {
        data.insert(data.end(), buffer, buffer + file.gcount());
    }

    return calculate(reinterpret_cast<const char*>(data.data()), data.size(), algorithm);
#endif
}

std::string FileHasher::calculate_streaming(const std::string& file_path,
                                             HashAlgorithm algorithm,
                                             std::size_t chunk_bytes) {
    std::ifstream file(file_path, std::ios::binary);
    if (!file) {
        FALCON_LOG_ERROR_STREAM("无法打开文件: " << file_path);
        return "";
    }
    if (chunk_bytes == 0) chunk_bytes = 256 * 1024;

#if defined(FALCON_USE_OPENSSL) || defined(FALCON_HAS_OPENSSL)
    const char* md_type = nullptr;
    switch (algorithm) {
        case HashAlgorithm::MD5:    md_type = "MD5"; break;
        case HashAlgorithm::SHA1:   md_type = "SHA1"; break;
        case HashAlgorithm::SHA256: md_type = "SHA256"; break;
        case HashAlgorithm::SHA512: md_type = "SHA512"; break;
        default: md_type = "";
    }

    // 注入命中时短路真实调用，避免已创建 ctx 在失败路径泄漏
    EVP_MD_CTX* mdctx =
        detail::inject_failure(detail::InjectPoint::FileHashStreamCtxNew)
            ? nullptr
            : EVP_MD_CTX_new();
    if (!mdctx) {
        FALCON_LOG_ERROR_STREAM("创建 EVP_MD_CTX 失败");
        return "";
    }
    const EVP_MD* md = EVP_get_digestbyname(md_type);
    if (!md) {
        FALCON_LOG_ERROR_STREAM("获取哈希算法失败: " << md_type);
        EVP_MD_CTX_free(mdctx);
        return "";
    }
    if (detail::inject_failure(detail::InjectPoint::FileHashStreamDigestInit) ||
        EVP_DigestInit_ex(mdctx, md, nullptr) != 1) {
        FALCON_LOG_ERROR_STREAM("初始化哈希失败");
        EVP_MD_CTX_free(mdctx);
        return "";
    }

    std::vector<char> buffer(chunk_bytes);
    while (file.read(buffer.data(),
                     static_cast<std::streamsize>(buffer.size())) ||
           file.gcount() > 0) {
        const std::size_t bytes_read = static_cast<std::size_t>(file.gcount());
        if (detail::inject_failure(detail::InjectPoint::FileHashStreamDigestUpdate) ||
            EVP_DigestUpdate(mdctx, buffer.data(), bytes_read) != 1) {
            FALCON_LOG_ERROR_STREAM("更新哈希失败");
            EVP_MD_CTX_free(mdctx);
            return "";
        }
        if (file.eof()) break;
    }

    unsigned char hash_value[EVP_MAX_MD_SIZE];
    unsigned int hash_len = 0;
    if (detail::inject_failure(detail::InjectPoint::FileHashStreamDigestFinal) ||
        EVP_DigestFinal_ex(mdctx, hash_value, &hash_len) != 1) {
        FALCON_LOG_ERROR_STREAM("完成哈希失败");
        EVP_MD_CTX_free(mdctx);
        return "";
    }
    EVP_MD_CTX_free(mdctx);

    std::ostringstream oss;
    for (unsigned int i = 0; i < hash_len; i++) {
        oss << std::hex << std::setw(2) << std::setfill('0')
            << static_cast<int>(hash_value[i]);
    }
    return oss.str();
#else
    (void)algorithm;
    FALCON_LOG_ERROR_STREAM("File hashing requires OpenSSL; no digest was produced");
    return {};
#endif
}

std::string FileHasher::calculate(const char* data, std::size_t size,
                                   HashAlgorithm algorithm) {
#if defined(FALCON_USE_OPENSSL) || defined(FALCON_HAS_OPENSSL)
    // 选择哈希算法
    const char* md_type = nullptr;
    switch (algorithm) {
        case HashAlgorithm::MD5:    md_type = "MD5"; break;
        case HashAlgorithm::SHA1:   md_type = "SHA1"; break;
        case HashAlgorithm::SHA256: md_type = "SHA256"; break;
        case HashAlgorithm::SHA512: md_type = "SHA512"; break;
        // 未知枚举值（如损坏的持久化字段）：交由 EVP 获取失败防御统一
        // 拒绝。不能把 nullptr 传给 EVP_get_digestbyname——Linux OpenSSL
        // 防 null，Windows OpenSSL 会解引用崩溃（CI SEH 0xc0000005 实证）
        default: md_type = "";
    }

    // 使用 OpenSSL 3.0 EVP API（注入命中时短路真实调用，避免已创建
    // ctx 在失败路径泄漏）
    EVP_MD_CTX* mdctx =
        detail::inject_failure(detail::InjectPoint::FileHashCalcCtxNew)
            ? nullptr
            : EVP_MD_CTX_new();
    if (!mdctx) {
        FALCON_LOG_ERROR_STREAM("创建 EVP_MD_CTX 失败");
        return "";
    }

    const EVP_MD* md = EVP_get_digestbyname(md_type);
    if (!md) {
        FALCON_LOG_ERROR_STREAM("获取哈希算法失败: " << md_type);
        EVP_MD_CTX_free(mdctx);
        return "";
    }

    if (detail::inject_failure(detail::InjectPoint::FileHashCalcDigestInit) ||
        EVP_DigestInit_ex(mdctx, md, nullptr) != 1) {
        FALCON_LOG_ERROR_STREAM("初始化哈希失败");
        EVP_MD_CTX_free(mdctx);
        return "";
    }

    if (detail::inject_failure(detail::InjectPoint::FileHashCalcDigestUpdate) ||
        EVP_DigestUpdate(mdctx, data, size) != 1) {
        FALCON_LOG_ERROR_STREAM("更新哈希失败");
        EVP_MD_CTX_free(mdctx);
        return "";
    }

    unsigned char hash_value[EVP_MAX_MD_SIZE];
    unsigned int hash_len = 0;
    if (detail::inject_failure(detail::InjectPoint::FileHashCalcDigestFinal) ||
        EVP_DigestFinal_ex(mdctx, hash_value, &hash_len) != 1) {
        FALCON_LOG_ERROR_STREAM("完成哈希失败");
        EVP_MD_CTX_free(mdctx);
        return "";
    }

    EVP_MD_CTX_free(mdctx);

    // 转换为十六进制字符串
    std::ostringstream oss;
    for (unsigned int i = 0; i < hash_len; i++) {
        oss << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(hash_value[i]);
    }

    return oss.str();
#else
    (void)data;
    (void)size;
    (void)algorithm;
    FALCON_LOG_ERROR_STREAM("File hashing requires OpenSSL; no digest was produced");
    return {};
#endif
}

HashResult FileHasher::verify(const std::string& file_path,
                               const std::string& expected_hash,
                               HashAlgorithm algorithm) {
    HashResult result;
    result.algorithm = algorithm;
    result.expected = expected_hash;

    // 计算实际哈希
    result.calculated = calculate(file_path, algorithm);

    // 比较哈希值（不区分大小写）
    if (result.calculated.length() == result.expected.length()) {
        result.valid = std::equal(
            result.calculated.begin(), result.calculated.end(),
            result.expected.begin(),
            [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) ==
                       std::tolower(static_cast<unsigned char>(b));
            }
        );
    }

    return result;
}

std::vector<HashResult> FileHasher::verify_multiple(
    const std::string& file_path,
    const std::vector<std::pair<std::string, HashAlgorithm>>& expected_hashes) {
    std::vector<HashResult> results;

    for (const auto& [hash, algo] : expected_hashes) {
        results.push_back(verify(file_path, hash, algo));
    }

    return results;
}

HashResult FileHasher::verify_streaming(const std::string& file_path,
                                         const std::string& expected_hash,
                                         HashAlgorithm algorithm) {
    HashResult result;
    result.algorithm = algorithm;
    result.expected = expected_hash;

    result.calculated = calculate_streaming(file_path, algorithm);

    if (result.calculated.length() == result.expected.length()) {
        result.valid = std::equal(
            result.calculated.begin(), result.calculated.end(),
            result.expected.begin(),
            [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) ==
                       std::tolower(static_cast<unsigned char>(b));
            }
        );
    }

    return result;
}

FileIntegrityResult verify_download_integrity(
    const DownloadTask::Ptr& task, const std::string& file_path,
    std::optional<std::uint64_t> expected_size,
    const std::string& expected_digest, HashAlgorithm algorithm) {
    FileIntegrityResult result;
    result.digest_expected = !expected_digest.empty();
    if (task) {
        if (!result.digest_expected) {
            task->clear_verification();
        } else {
            VerificationInfo info;
            switch (algorithm) {
                case HashAlgorithm::MD5: info.algorithm = "md5"; break;
                case HashAlgorithm::SHA1: info.algorithm = "sha-1"; break;
                case HashAlgorithm::SHA256: info.algorithm = "sha-256"; break;
                case HashAlgorithm::SHA512: info.algorithm = "sha-512"; break;
            }
            info.expected_hash = expected_digest;
            info.status = VerificationStatus::InProgress;
            task->update_verification(info);
        }
    }

    std::error_code ec;
    if (!std::filesystem::is_regular_file(file_path, ec) || ec) {
        result.error = "Output is missing or is not a regular file";
    } else {
        const auto size = std::filesystem::file_size(file_path, ec);
        if (ec) {
            result.error = "Unable to read output file size";
        } else {
            result.actual_size = static_cast<std::uint64_t>(size);
            result.complete = !expected_size || result.actual_size == *expected_size;
            if (!result.complete) result.error = "Output size does not match expected size";
        }
    }

    if (result.complete && result.digest_expected) {
        try {
            const auto hash = FileHasher::verify_streaming(
                file_path, expected_digest, algorithm);
            result.calculated_digest = hash.calculated;
            // An unavailable hash backend or read failure must never turn an
            // empty expected/calculated pair into a successful verification.
            result.digest_valid = !hash.calculated.empty() && hash.valid;
            result.verified = result.digest_valid;
            if (!result.digest_valid) result.error = "Output digest does not match";
        } catch (...) {
            result.error = "Unable to calculate output digest";
        }
    }

    if (task && result.digest_expected) {
        VerificationInfo info;
        switch (algorithm) {
            case HashAlgorithm::MD5: info.algorithm = "md5"; break;
            case HashAlgorithm::SHA1: info.algorithm = "sha-1"; break;
            case HashAlgorithm::SHA256: info.algorithm = "sha-256"; break;
            case HashAlgorithm::SHA512: info.algorithm = "sha-512"; break;
        }
        info.expected_hash = expected_digest;
        info.calculated_hash = result.calculated_digest;
        info.status = result.verified ? VerificationStatus::Passed
                                     : VerificationStatus::Failed;
        task->update_verification(info);
    }
    return result;
}

HashAlgorithm FileHasher::detect_algorithm(const std::string& hash) {
    switch (hash.length()) {
        case 32: return HashAlgorithm::MD5;
        case 40: return HashAlgorithm::SHA1;
        case 64: return HashAlgorithm::SHA256;
        case 128: return HashAlgorithm::SHA512;
        default: return HashAlgorithm::SHA256;  // 默认 SHA256
    }
}

std::size_t FileHasher::get_hash_length(HashAlgorithm algorithm) {
    switch (algorithm) {
        case HashAlgorithm::MD5:    return 32;
        case HashAlgorithm::SHA1:   return 40;
        case HashAlgorithm::SHA256: return 64;
        case HashAlgorithm::SHA512: return 128;
        default: return 64;
    }
}

//==============================================================================
// HashVerifyCommand 实现
//==============================================================================

HashVerifyCommand::HashVerifyCommand(const std::string& file_path,
                                     const std::string& expected_hash,
                                     HashAlgorithm algorithm)
    : file_path_(file_path)
    , expected_hash_(expected_hash)
    , algorithm_(algorithm)
{
}

bool HashVerifyCommand::execute() const {
    result_ = FileHasher::verify(file_path_, expected_hash_, algorithm_);

    if (result_.valid) {
        FALCON_LOG_INFO_STREAM("哈希验证通过: " << file_path_);
    } else {
        FALCON_LOG_WARN_STREAM("哈希验证失败: " << file_path_);
        FALCON_LOG_WARN_STREAM("  期望: " << result_.expected);
        FALCON_LOG_WARN_STREAM("  实际: " << result_.calculated);
    }

    return result_.valid;
}

//==============================================================================
// PieceHashVerifier 实现
//==============================================================================

PieceHashVerifier::PieceHashVerifier(std::size_t piece_size,
                                     std::vector<std::string> piece_hashes)
    : piece_size_(piece_size)
    , piece_hashes_(std::move(piece_hashes))
{
}

std::vector<bool> PieceHashVerifier::verify(const std::string& file_path) const {
    std::vector<bool> results(piece_hashes_.size(), false);

    std::ifstream file(file_path, std::ios::binary);
    if (!file) {
        FALCON_LOG_ERROR_STREAM("无法打开文件: " << file_path);
        return results;
    }

    std::vector<char> buffer(piece_size_);

    for (std::size_t i = 0; i < piece_hashes_.size(); ++i) {
        file.read(buffer.data(), static_cast<std::streamsize>(piece_size_));
        std::size_t bytes_read = static_cast<std::size_t>(file.gcount());

        if (bytes_read == 0) {
            break;  // 文件结束
        }

        // 计算当前块的 SHA1 哈希
        std::string calculated = FileHasher::calculate(buffer.data(), bytes_read, HashAlgorithm::SHA1);

        // 比较（不区分大小写）
        results[i] = (calculated.length() == piece_hashes_[i].length() &&
            std::equal(calculated.begin(), calculated.end(),
                      piece_hashes_[i].begin(),
                      [](char a, char b) {
                          return std::tolower(static_cast<unsigned char>(a)) ==
                                 std::tolower(static_cast<unsigned char>(b));
                      }));
    }

    const auto valid_count = std::count(results.begin(), results.end(), true);
    FALCON_LOG_INFO_STREAM("分块哈希验证完成: " << valid_count << "/" << results.size() << " 通过");

    return results;
}

} // namespace falcon
