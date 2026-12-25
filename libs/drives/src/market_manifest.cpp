#include <falcon/drives/market_manifest.hpp>

#include <nlohmann/json.hpp>

#include <openssl/evp.h>
#include <openssl/sha.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace falcon::drives {
namespace {

using json = nlohmann::json;

std::string to_hex(const std::uint8_t* data, std::size_t len) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 0x0f]);
    }
    return out;
}

bool from_hex(const std::string& hex, std::vector<std::uint8_t>& out) {
    if (hex.size() % 2 != 0) return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    out.clear();
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const int hi = nibble(hex[i]);
        const int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return true;
}

bool is_hex_public_key(const std::string& hex) {
    std::vector<std::uint8_t> out;
    return from_hex(hex, out) && out.size() == 32;
}

bool ed25519_verify_hex(const std::string& pub_hex,
                        const std::vector<std::uint8_t>& message,
                        const std::string& sig_hex) {
    std::vector<std::uint8_t> pub;
    std::vector<std::uint8_t> sig;
    if (!from_hex(pub_hex, pub) || pub.size() != 32) return false;
    if (!from_hex(sig_hex, sig) || sig.size() != 64) return false;
    EVP_PKEY* key = EVP_PKEY_new_raw_public_key_ex(
        nullptr, "ED25519", nullptr, pub.data(), pub.size());
    if (!key) return false;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    bool ok = false;
    if (ctx) {
        ok = EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, key) == 1
             && EVP_DigestVerify(ctx, sig.data(), sig.size(),
                                 message.data(), message.size()) == 1;
        EVP_MD_CTX_free(ctx);
    }
    EVP_PKEY_free(key);
    return ok;
}

std::string json_canonical(const json& doc) {
    // nlohmann::json::object_t 是无序 map——dump 前按键排序可复现
    const json sorted = [&]() {
        json out = json::object();
        for (auto it = doc.items().begin(); it != doc.items().end(); ++it) {
            out[it.key()] = it.value();
        }
        return out;
    }();
    return sorted.dump(-1);
}

} // namespace

std::string canonical_manifest_bytes(const MarketManifest& manifest) {
    json doc;
    doc["version"] = manifest.version;
    doc["publisher_id"] = manifest.publisher_id;
    doc["publisher_public_key"] = manifest.publisher_public_key;
    json arr = json::array();
    for (const auto& p : manifest.plugins) {
        json e;
        e["name"] = p.name;
        e["version"] = p.version;
        e["abi_version"] = p.abi_version;
        e["platforms"] = p.platforms;
        e["license"] = p.license;
        json perms = json::array();
        for (const auto& perm : p.permissions) perms.push_back(perm.name);
        e["permissions"] = perms;
        e["url"] = p.url;
        e["sha256"] = p.sha256;
        e["payload_path"] = p.payload_path;
        arr.push_back(e);
    }
    doc["plugins"] = arr;
    return json_canonical(doc);
}

std::string current_abi_version() {
    return "1";  // falcon/abi/drive_api.h ABI major
}

std::string current_platform() {
#if defined(_WIN32)
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#else
    return "linux";
#endif
}

std::string sha256_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    char buf[65536];
    while (in) {
        in.read(buf, sizeof(buf));
        const auto n = in.gcount();
        if (n > 0) SHA256_Update(&ctx, buf, static_cast<std::size_t>(n));
    }
    std::uint8_t digest[SHA256_DIGEST_LENGTH];
    SHA256_Final(digest, &ctx);
    return to_hex(digest, sizeof(digest));
}

ManifestStatus verify_manifest(const std::string& json_text, MarketManifest& out) {
    json doc;
    try {
        doc = json::parse(json_text);
    } catch (const json::exception&) {
        return ManifestStatus::kBadJson;
    }
    if (!doc.is_object()) return ManifestStatus::kBadJson;
    try {
    const std::string version_str = doc.value("version", "");
    if (version_str != "1" && version_str != std::to_string(kMarketManifestVersion)) {
        return ManifestStatus::kBadVersion;
    }
    out.version = kMarketManifestVersion;
    out.publisher_id = doc.value("publisher_id", "");
    out.publisher_public_key = doc.value("publisher_public_key", "");
    out.signature = doc.value("signature", "");
    if (!is_hex_public_key(out.publisher_public_key)) return ManifestStatus::kNoPublisherKey;
    if (out.signature.empty()) return ManifestStatus::kBadSignature;

    out.plugins.clear();
    if (doc.contains("plugins") && doc["plugins"].is_array()) {
        for (const auto& item : doc["plugins"]) {
            if (!item.is_object()) continue;
            MarketPluginEntry e;
            e.name = item.value("name", "");
            e.version = item.value("version", "");
            e.abi_version = item.value("abi_version", "");
            e.license = item.value("license", "");
            e.url = item.value("url", "");
            e.sha256 = item.value("sha256", "");
            e.payload_path = item.value("payload_path", "");
            if (item.contains("platforms") && item["platforms"].is_array()) {
                for (const auto& p : item["platforms"]) {
                    if (p.is_string()) e.platforms.push_back(p.get<std::string>());
                }
            }
            if (item.contains("permissions") && item["permissions"].is_array()) {
                for (const auto& p : item["permissions"]) {
                    if (p.is_string()) e.permissions.push_back(MarketPermission{p.get<std::string>()});
                }
            }
            out.plugins.push_back(std::move(e));
        }
    }

    const auto canonical = canonical_manifest_bytes(out);
    if (!ed25519_verify_hex(out.publisher_public_key,
                            std::vector<std::uint8_t>(canonical.begin(), canonical.end()),
                            out.signature)) {
        return ManifestStatus::kBadSignature;
    }
    return ManifestStatus::kOk;
    } catch (const json::exception&) {
        // Type-mismatched fields (e.g. numeric version in the input file)
        // must never escape: callers treat any throw as a malformed index.
        return ManifestStatus::kBadJson;
    }
}

MarketInstaller::MarketInstaller(std::string plugin_dir, std::string quarantine_dir)
    : plugin_dir_(std::move(plugin_dir)),
      quarantine_dir_(std::move(quarantine_dir)) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(plugin_dir_, ec);
    fs::create_directories(quarantine_dir_, ec);
    record_path_ = quarantine_dir_ + "/install-record.jsonl";
}

std::string MarketInstaller::record_path() const { return record_path_; }

bool MarketInstaller::rollback(const std::string& installed_path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const bool removed = fs::remove(installed_path, ec);
    if (ec) return false;
    std::ofstream out(record_path_, std::ios::app);
    if (out) {
        json rec;
        rec["event"] = "rollback";
        rec["path"] = installed_path;
        rec["at"] = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count();
        out << rec.dump() << "\n";
    }
    return removed;
}

InstallResult MarketInstaller::install(const MarketPluginEntry& entry) {
    namespace fs = std::filesystem;
    InstallResult result;
    if (entry.abi_version != current_abi_version()) {
        result.status = ManifestStatus::kAbiosMismatch;
        result.message = "ABI mismatch: manifest abi=" + entry.abi_version;
        return result;
    }
    if (!entry.platforms.empty()) {
        const auto& here = current_platform();
        if (std::find(entry.platforms.begin(), entry.platforms.end(), here) == entry.platforms.end()) {
            result.status = ManifestStatus::kPlatformUnsupported;
            result.message = "platform not supported: " + here;
            return result;
        }
    }
    if (entry.license.empty()) {
        result.status = ManifestStatus::kLicenseMissing;
        result.message = "license is required";
        return result;
    }
    const fs::path source(entry.payload_path);
    if (!fs::exists(source)) {
        result.status = ManifestStatus::kDownloadFailed;
        result.message = "payload not found: " + entry.payload_path;
        return result;
    }
    const fs::path staged = fs::path(quarantine_dir_) / source.filename();
    std::error_code ec;
    fs::copy_file(source, staged, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        result.status = ManifestStatus::kDownloadFailed;
        result.message = "stage failed: " + ec.message();
        return result;
    }
    const std::string actual = sha256_file(staged.string());
    std::string expected = entry.sha256;
    std::transform(expected.begin(), expected.end(), expected.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    if (actual != expected) {
        fs::remove(staged, ec);
        result.status = ManifestStatus::kShaMismatch;
        result.message = "sha256 mismatch";
        return result;
    }
    const fs::path live = fs::path(plugin_dir_) / source.filename();
    fs::rename(staged, live, ec);
    if (ec) {
        fs::remove(staged, ec);
        result.status = ManifestStatus::kDownloadFailed;
        result.message = "promote failed: " + ec.message();
        return result;
    }
    result.installed_path = live.string();
    {
        std::ofstream out(record_path_, std::ios::app);
        if (out) {
            json rec;
            rec["event"] = "install";
            rec["name"] = entry.name;
            rec["version"] = entry.version;
            rec["path"] = result.installed_path;
            rec["sha256"] = actual;
            rec["at"] = std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::system_clock::now().time_since_epoch()).count();
            out << rec.dump() << "\n";
        }
    }
    return result;
}

} // namespace falcon::drives
