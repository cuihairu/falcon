/**
 * @file device_signing_key.cpp
 * @brief Independent persisted signing key — implementation
 * @author Falcon Team
 * @date 2026-12-05
 *
 * 文件格式（JSON，与 falcon-pairing.json 同风格）：
 *   {"version":1,"public_key":<64hex>,"secret_key":<64hex>,"created_at":<秒>}
 * 载入时重推 Ed25519 公钥与文件内 public_key 比对——文件声称的身份必须
 * 能由其种子推出（占有性证明），否则按损坏轮换。
 */

#include "falcon/protocols/net/device_signing_key.hpp"

#include <nlohmann/json.hpp>

#include <openssl/rand.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <system_error>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace falcon::net {
namespace {

constexpr int kFileVersion = 1;

std::string to_hex(const uint8_t* data, std::size_t len)
{
    static const char* hexdigits = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out += hexdigits[data[i] >> 4];
        out += hexdigits[data[i] & 0x0F];
    }
    return out;
}

bool hex_to_bytes(const std::string& hex, uint8_t* out, std::size_t len)
{
    if (hex.size() != len * 2) {
        return false;
    }
    for (std::size_t i = 0; i < len; ++i) {
        const auto nib = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        const int hi = nib(hex[i * 2]);
        const int lo = nib(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

/// POSIX 尽力 0600（密钥文件属主可读写）；Windows 无 POSIX 权限位，跳过
void restrict_permissions_best_effort(const std::string& path)
{
#if !defined(_WIN32)
    ::chmod(path.c_str(), 0600);
#else
    (void)path;
#endif
}

nlohmann::json record_to_json(const SigningKeyRecord& r)
{
    return nlohmann::json{
        {"version", kFileVersion},
        {"public_key", to_hex(r.public_key.data(), r.public_key.size())},
        {"secret_key", to_hex(r.secret_key.data(), r.secret_key.size())},
        {"created_at", r.created_at},
    };
}

/// 从 JSON 载入并做占有性校验；失败返回 false（调用方按损坏轮换）
bool record_from_json(const nlohmann::json& doc, SigningKeyRecord& r)
{
    if (!doc.is_object() || doc.value("version", 0) != kFileVersion) {
        return false;
    }
    if (!doc.contains("public_key") || !doc.contains("secret_key")
        || !doc["public_key"].is_string() || !doc["secret_key"].is_string()) {
        return false;
    }
    std::array<uint8_t, kDeviceSecretBytes> seed{};
    if (!hex_to_bytes(doc["secret_key"].get<std::string>(), seed.data(),
                      seed.size())) {
        return false;
    }
    std::array<uint8_t, kDeviceIdBytes> claimed{};
    if (!hex_to_bytes(doc["public_key"].get<std::string>(), claimed.data(),
                      claimed.size())) {
        return false;
    }
    // 占有性证明：文件声称的公钥必须能由其种子推出（防文件冒认身份）
    DeviceIdentity derived;
    if (!ed25519_keypair_from_seed(seed, derived)) {
        return false;
    }
    if (derived.public_key != claimed) {
        return false;
    }
    r.secret_key = seed;
    r.public_key = derived.public_key;
    return true;
}

bool persist(const std::string& path, const SigningKeyRecord& r,
             std::string& note)
{
    // 父目录不存在则创建（与 falcon-pairing.json 同姿态）
    const std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        if (ec && !std::filesystem::is_directory(p.parent_path())) {
            note = "cannot create key directory: " + ec.message();
            return false;
        }
    }
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ofstream::trunc | std::ofstream::binary);
        if (!f) {
            note = "cannot open key file for write";
            return false;
        }
        f << record_to_json(r).dump(2);
        f.close();
        if (f.fail()) {
            note = "key file write failed";
            return false;
        }
    }
    restrict_permissions_best_effort(tmp);
    // tmp + rename 原子替换；Windows 对已存在目标的 rename 可能拒绝，
    // 退一次「先删后换」（窗口内崩溃=丢钥重生成，轮换语义兜得住）
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(tmp, path, ec);
        if (ec) {
            note = "key file rename failed: " + ec.message();
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    restrict_permissions_best_effort(path);
    return true;
}

/// 随机 32 字节种子：OpenSSL RAND 优先（密码学面），失败退 std::random_device
bool random_seed(std::array<uint8_t, kDeviceSecretBytes>& seed)
{
    if (RAND_bytes(seed.data(), static_cast<int>(seed.size())) == 1) {
        return true;
    }
    std::random_device rd;
    for (auto& b : seed) {
        b = static_cast<uint8_t>(rd() & 0xFF);
    }
    return true;
}

} // namespace

bool load_or_create_signing_key(const std::string& path,
                                SigningKeyLoadResult& out)
{
    out = {};
    if (path.empty()) {
        return false;
    }

    bool file_exists = false;
    {
        std::error_code ec;
        file_exists = std::filesystem::exists(path, ec);
    }

    std::ifstream f(path, std::ifstream::binary);
    if (f) {
        try {
            nlohmann::json doc = nlohmann::json::parse(f);
            SigningKeyRecord r;
            if (record_from_json(doc, r)) {
                // created_at 仅审计用：缺席/形状不对不影响身份
                if (doc.contains("created_at") && doc["created_at"].is_number_integer()) {
                    r.created_at = doc["created_at"].get<std::int64_t>();
                }
                out.record = r;
                return true;
            }
        } catch (const nlohmann::json::exception&) {
            // 落到损坏轮换
        }
    }

    // 无文件（首跑）或不可用（损坏/冒认）→ 生成新钥
    SigningKeyRecord r;
    if (!random_seed(r.secret_key)) {
        return false;
    }
    DeviceIdentity pair;
    if (!ed25519_keypair_from_seed(r.secret_key, pair)) {
        return false;
    }
    r.public_key = pair.public_key;
    r.created_at = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                       .count();
    if (!persist(path, r, out.note)) {
        return false;
    }
    out.record = r;
    out.created = true;
    out.rotated = file_exists;
    if (out.rotated) {
        out.note = "previous signing key file was unusable; new key generated "
                   "(existing authorizations for the old key are void)";
    }
    return true;
}

} // namespace falcon::net
