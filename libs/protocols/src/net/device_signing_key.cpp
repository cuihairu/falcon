/**
 * @file device_signing_key.cpp
 * @brief Independent persisted signing key — implementation
 * @author Falcon Team
 * @date 2026-12-05
 *
 * File format (JSON, same style as falcon-pairing.json):
 *   {"version":1,"public_key":<64hex>,"secret_key":<64hex>,"created_at":<seconds>}
 * On load the Ed25519 public key is re-derived and compared with the stored
 * public_key: the claimed identity must follow from its seed (proof of
 * possession), otherwise the file rotates as corrupt.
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

/// POSIX best-effort 0600 (key file owner read/write); Windows has no POSIX mode bits, skip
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

/// Load from JSON and verify possession; false means the caller rotates as corrupt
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
    // Proof of possession: the claimed public key must be derived from its seed
    // (prevents a file from impersonating an identity)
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
    // Create the parent directory when missing (same stance as falcon-pairing.json)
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
    // tmp + rename for atomic replace; Windows may refuse rename over an
    // existing target, so fall back once to remove-then-rename (a crash in the
    // window means a lost key regenerated; rotation semantics cover it)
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

/// Random 32-byte seed: OpenSSL RAND first (cryptographic), std::random_device as fallback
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

    // The read handle must be closed before the rotation path renames over
    // the file: Windows refuses rename-over-open-file (sharing violation).
    {
        std::ifstream f(path, std::ifstream::binary);
        if (f) {
            try {
                nlohmann::json doc = nlohmann::json::parse(f);
                SigningKeyRecord r;
                if (record_from_json(doc, r)) {
                    // created_at is audit-only: absent/misshapen never gates identity
                    if (doc.contains("created_at") && doc["created_at"].is_number_integer()) {
                        r.created_at = doc["created_at"].get<std::int64_t>();
                    }
                    out.record = r;
                    return true;
                }
            } catch (const nlohmann::json::exception&) {
                // fall through to corrupt-rotation
            }
        }
    }

    // No file (first run) or unusable (corrupt/forged) -> generate a new key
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
