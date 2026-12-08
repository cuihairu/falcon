/**
 * @file crypto_util.cpp
 * @brief 密码学小件实现（OpenSSL EVP / RAND）
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "crypto_util.hpp"

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <stdexcept>
#include <vector>

namespace falcon::accountd {
namespace {

const char* const k_b64url =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

std::string to_hex(const unsigned char* data, size_t len)
{
    static const char* hex = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(hex[data[i] >> 4]);
        out.push_back(hex[data[i] & 0x0F]);
    }
    return out;
}

} // namespace

std::string sha256_hex(const std::string& data)
{
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int md_len = 0;
    if (!EVP_Digest(data.data(), data.size(), md, &md_len, EVP_sha256(), nullptr)) {
        throw std::runtime_error("sha256 failed");
    }
    return to_hex(md, md_len);
}

std::string sha256_with_salt(const std::string& salt, const std::string& data)
{
    return sha256_hex(salt + data);
}

std::string random_bytes(size_t n)
{
    std::string out(n, '\0');
    if (n > 0 && RAND_bytes(reinterpret_cast<unsigned char*>(out.data()),
                            static_cast<int>(n)) != 1) {
        throw std::runtime_error("RAND_bytes failed");
    }
    return out;
}

std::string random_token_base64url(size_t n)
{
    const std::string raw = random_bytes(n);
    std::string out;
    out.reserve(((n * 8) + 5) / 6);
    int bits = 0;
    unsigned int acc = 0;
    for (unsigned char c : raw) {
        acc = (acc << 8) | c;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            out.push_back(k_b64url[(acc >> bits) & 0x3F]);
        }
    }
    if (bits > 0) {
        out.push_back(k_b64url[(acc << (6 - bits)) & 0x3F]);
    }
    return out;
}

std::string random_six_digit_code()
{
    // 2^32 取模 10^6 的偏置 < 0.001%（验证码一次性 10 分钟窗口，可忽略）
    const std::string raw = random_bytes(4);
    const std::uint32_t v =
        (static_cast<std::uint32_t>(static_cast<unsigned char>(raw[0])) << 24) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(raw[1])) << 16) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(raw[2])) << 8) |
        static_cast<std::uint32_t>(static_cast<unsigned char>(raw[3]));
    const std::uint32_t code = v % 1000000u;
    char buf[7];
    std::snprintf(buf, sizeof(buf), "%06u", static_cast<unsigned>(code));
    return buf;
}

bool constant_time_equals(const std::string& a, const std::string& b)
{
    // 逐字节累积差值，长度泄露不可避免（哈希定长，口径内不敏感）
    const unsigned char* pa = reinterpret_cast<const unsigned char*>(a.data());
    const unsigned char* pb = reinterpret_cast<const unsigned char*>(b.data());
    size_t la = a.size();
    size_t lb = b.size();
    unsigned char diff = (la == lb) ? 0 : 1;
    const size_t n = (la < lb) ? la : lb;
    for (size_t i = 0; i < n; ++i) {
        diff |= static_cast<unsigned char>(pa[i] ^ pb[i]);
    }
    return diff == 0;
}

std::uint64_t random_u64()
{
    const std::string raw = random_bytes(8);
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v = (v << 8) | static_cast<unsigned char>(raw[static_cast<size_t>(i)]);
    }
    return v;
}

} // namespace falcon::accountd
