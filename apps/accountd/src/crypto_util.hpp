/**
 * @file crypto_util.hpp
 * @brief 账号服务密码学小件：sha256 hex、随机字节、常数时间比较
 *        （OpenSSL EVP；验证码哈希与 refresh 令牌指纹共用）
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace falcon::accountd {

/// sha256(data) 的十六进制小写串（64 字符）
std::string sha256_hex(const std::string& data);

/// sha256(salt + data)——验证码哈希口径（§2 code_hash = sha256(code + 盐)）
std::string sha256_with_salt(const std::string& salt, const std::string& data);

/// n 字节 CSPRNG（OpenSSL RAND_bytes；失败抛 std::runtime_error）
std::string random_bytes(size_t n);

/// n 字节随机 → base64url（无填充；256 bit → 43 字符，refresh 令牌形制）
std::string random_token_base64url(size_t n);

/// 6 位数字验证码（CSPRNG 取模偏置在 10^6 尺度可忽略；前导零保留）
std::string random_six_digit_code();

/// 常数时间字节串比较（防时序侧信道；长度不同立即 false）
bool constant_time_equals(const std::string& a, const std::string& b);

/// 256 bit 随机整数（falcon_id 抽样用；big-endian 8 字节组帧）
std::uint64_t random_u64();

} // namespace falcon::accountd
