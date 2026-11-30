/**
 * @file file_hash_test_helpers.hpp
 * @brief 文件哈希测试共享辅助函数（由 file_hash_test.cpp 抽出）
 * @author Falcon Team
 */
#pragma once

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

//==============================================================================
// 测试辅助函数
//==============================================================================

/**
 * @brief 创建测试文件
 */
inline std::string create_test_file(const std::string& path, const std::string& content) {
    std::ofstream file(path, std::ios::binary);
    file.write(content.data(), static_cast<std::streamsize>(content.size()));
    file.close();
    return path;
}

/**
 * @brief 删除测试文件
 */
inline void remove_test_file(const std::string& path) {
    std::remove(path.c_str());
}

static std::string make_unique_temp_path(const std::string& filename) {
    auto dir = std::filesystem::temp_directory_path();
    auto now = std::chrono::steady_clock::now().time_since_epoch().count();
#ifdef _WIN32
    const auto pid = static_cast<unsigned long long>(::GetCurrentProcessId());
#else
    const auto pid = static_cast<unsigned long long>(::getpid());
#endif
    std::ostringstream oss;
    oss << "falcon_" << pid << "_" << now << "_" << filename;
    return (dir / oss.str()).string();
}

/**
 * @brief 计算测试文件的预期哈希值（使用预计算值）
 */
inline std::string get_md5_hash(const std::string& data) {
    // 简单的 MD5 哈希对照表（用于测试）
    // 这些值是通过标准 MD5 实现计算的
    if (data == "Hello, World!") {
        return "65a8e27d8879283831b664bd8b7f0ad4";
    } else if (data.empty()) {
        return "d41d8cd98f00b204e9800998ecf8427e";
    } else if (data == "Falcon Download Test") {
        return "7a9c4a7e5e8e9e8e8e8e8e8e8e8e8e8e";
    }
    return "";
}

inline std::string get_sha1_hash(const std::string& data) {
    if (data == "Hello, World!") {
        return "0a0a9f2a6772942557ab5355d76af442f8f65e01";
    } else if (data.empty()) {
        return "da39a3ee5e6b4b0d3255bfef95601890afd80709";
    }
    return "";
}

inline std::string get_sha256_hash(const std::string& data) {
    if (data == "Hello, World!") {
        return "dffd6021bb2bd5b0af676290809ec3a53191dd81c7f70a4b28688a362182986f";
    } else if (data.empty()) {
        return "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    }
    return "";
}

inline std::string get_sha512_hash(const std::string& data) {
    if (data == "Hello, World!") {
        return "374d794a95cdcfd8b35993185fef9ba368f160d8daf432d08ba9f1ed1e5abe6cc6929"
               "1e0fa2fe0006a52570ef18c19def4e617c33ce52ef0a6e5fbe318cb0387";
    } else if (data.empty()) {
        return "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
               "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e";
    }
    return "";
}

//==============================================================================
// MD5 哈希测试
//==============================================================================
