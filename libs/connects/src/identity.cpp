#include <falcon/connects/identity.hpp>

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace falcon::connects {
namespace {

constexpr int kFileVersion = 1;

std::string to_hex(const std::uint8_t* data, std::size_t len) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out += digits[data[i] >> 4];
        out += digits[data[i] & 0x0F];
    }
    return out;
}  // GCOVR_EXCL_LINE

bool from_hex(const std::string& text, std::uint8_t* out, std::size_t len) {
    if (text.size() != len * 2) return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < len; ++i) {
        const int hi = nibble(text[2 * i]);
        const int lo = nibble(text[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return true;
}

// 由种子重推公钥，作为文件身份的持有证明：公钥字段与种子不匹配视为损坏。
bool keypair_from_seed(const std::array<std::uint8_t, kIdentityKeyBytes>& seed,
                       std::array<std::uint8_t, kIdentityKeyBytes>& public_key) {
    EVP_PKEY* raw = EVP_PKEY_new_raw_private_key_ex(
        nullptr, "ED25519", nullptr, seed.data(), seed.size());
    if (!raw) return false;
    std::size_t pub_len = public_key.size();
    const int ok = EVP_PKEY_get_raw_public_key(raw, public_key.data(), &pub_len);
    EVP_PKEY_free(raw);
    return ok == 1 && pub_len == public_key.size();
}

bool generate_identity(DeviceIdentity& id) {
    if (RAND_bytes(id.secret_key.data(), static_cast<int>(id.secret_key.size())) != 1) {
        return false;
    }
    return keypair_from_seed(id.secret_key, id.public_key);
}

bool parse_file(const std::string& text, DeviceIdentity& id) {
    // 极简 key=value 行格式，避免引入第三方 JSON 依赖：
    //   version=1
    //   public_key=<64 hex>
    //   secret_key=<64 hex>
    int version = 0;
    std::string pub_hex;
    std::string sec_hex;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        const std::string value = line.substr(eq + 1);
        if (key == "version") version = std::atoi(value.c_str());
        else if (key == "public_key") pub_hex = value;
        else if (key == "secret_key") sec_hex = value;
    }
    if (version != kFileVersion) return false;
    if (!from_hex(sec_hex, id.secret_key.data(), id.secret_key.size())) return false;

    std::array<std::uint8_t, kIdentityKeyBytes> derived{};
    if (!keypair_from_seed(id.secret_key, derived)) return false;
    std::array<std::uint8_t, kIdentityKeyBytes> claimed{};
    if (!from_hex(pub_hex, claimed.data(), claimed.size())) return false;
    if (claimed != derived) return false;  // 防文件冒认身份
    id.public_key = derived;
    return true;
}

std::string serialize(const DeviceIdentity& id) {
    std::string text = "version=" + std::to_string(kFileVersion) + "\n";
    text += "public_key=" + to_hex(id.public_key.data(), id.public_key.size()) + "\n";
    text += "secret_key=" + to_hex(id.secret_key.data(), id.secret_key.size()) + "\n";
    return text;
}  // GCOVR_EXCL_LINE

// tmp + rename 原子替换；失败时清理临时文件。
bool write_atomic(const std::string& path, const std::string& text) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path target(path);
    if (target.has_parent_path()) fs::create_directories(target.parent_path(), ec);
    if (ec) return false;
    const fs::path tmp = target.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << text;
        out.flush();
        if (!out) {
            fs::remove(tmp, ec);
            return false;
        }
    }
    fs::rename(tmp, target, ec);
    if (ec) {
        fs::remove(tmp, ec);  // GCOVR_EXCL_LINE
        return false;  // GCOVR_EXCL_LINE
    }
    // The file carries the device's Ed25519 private seed: restrict it to the
    // owner (the temp file was created with the process umask).
    std::error_code perm_ec;
    fs::permissions(target, fs::perms::owner_read | fs::perms::owner_write,
                    fs::perm_options::replace, perm_ec);
    return true;
}

}  // namespace

bool identity_from_seed(const std::array<std::uint8_t, kIdentityKeyBytes>& seed,
                        DeviceIdentity& out) {
    out.secret_key = seed;
    return keypair_from_seed(seed, out.public_key);
}

bool load_or_create_identity(const std::string& path, IdentityLoadResult& out) {
    if (!generate_identity(out.identity)) {
        out.note = "RAND_bytes / keypair generation failed";
        return false;
    }
    if (path.empty()) {
        out.note = "empty path: in-memory only";
        return false;
    }

    namespace fs = std::filesystem;
    std::error_code ec;
    // libstdc++ clears ec on ENOTDIR, so inspect the parent explicitly before
    // treating a path like "<regular-file>/identity.key" as nonexistent.
    const fs::path target(path);
    if (target.has_parent_path()) {
        std::error_code parent_ec;
        const bool parent_exists = fs::exists(target.parent_path(), parent_ec);
        if (parent_ec) {
            out.note = "cannot inspect identity file: " + parent_ec.message();
            return false;
        }
        if (parent_exists && !fs::is_directory(target.parent_path(), parent_ec)) {
            out.note = "cannot inspect identity file: parent is not a directory";
            return false;
        }
    }
    if (fs::exists(path, ec)) {
        // libstdc++ can open a directory with ifstream but throws on read;
        // treat it as an unreadable identity file instead of rotating it.
        if (fs::is_directory(path, ec)) {
            out.note = "cannot open identity file";
            return false;
        }
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            // The file exists but cannot be opened: never rotate over a
            // readable identity just because of a transient/permission error.
            out.note = "cannot open identity file";
            return false;
        }
        const std::string text((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
        DeviceIdentity loaded{};
        if (parse_file(text, loaded)) {
            out.identity = loaded;  // 重启复用：以文件为准
            out.note = "loaded existing identity";
            return true;
        }
        // 文件损坏：重新生成（已在函数开头生成），标 rotated。
        out.rotated = true;
        out.note = "corrupt identity file rotated";
    } else if (ec) {
        out.note = "cannot inspect identity file: " + ec.message();
        return false;
    } else {
        out.created = true;
        out.note = "created new identity";
    }

    if (!write_atomic(path, serialize(out.identity))) {
        out.note = "persist failed: in-memory only";
        return false;
    }
    return true;
}

bool identity_sign(const DeviceIdentity& id, const std::uint8_t* message,
                   std::size_t message_size,
                   std::array<std::uint8_t, kIdentitySignatureBytes>& signature) {
    EVP_PKEY* key = EVP_PKEY_new_raw_private_key_ex(
        nullptr, "ED25519", nullptr, id.secret_key.data(), id.secret_key.size());
    if (!key) return false;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    bool ok = false;
    if (ctx && EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, key) == 1) {
        std::size_t sig_len = signature.size();
        ok = EVP_DigestSign(ctx, signature.data(), &sig_len, message, message_size) == 1
             && sig_len == signature.size();
    }
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(key);
    return ok;
}

bool identity_verify(const std::array<std::uint8_t, kIdentityKeyBytes>& public_key,
                     const std::uint8_t* message, std::size_t message_size,
                     const std::array<std::uint8_t, kIdentitySignatureBytes>& signature) {
    EVP_PKEY* key = EVP_PKEY_new_raw_public_key_ex(
        nullptr, "ED25519", nullptr, public_key.data(), public_key.size());
    if (!key) return false;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    bool ok = false;
    if (ctx && EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, key) == 1) {
        ok = EVP_DigestVerify(ctx, signature.data(), signature.size(),
                              message, message_size) == 1;
    }
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(key);
    return ok;
}

}  // namespace falcon::connects
