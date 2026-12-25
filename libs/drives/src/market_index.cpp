/**
 * @file market_index.cpp
 * @brief Publisher-side index building and Ed25519 signing.
 */

#include <falcon/drives/market_index.hpp>

#include <nlohmann/json.hpp>

#include <openssl/evp.h>

#include <array>
#include <cctype>
#include <utility>

namespace falcon::drives {
namespace {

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

class Ed25519Key {
public:
    explicit Ed25519Key(const std::vector<std::uint8_t>& seed)
        : key_(EVP_PKEY_new_raw_private_key_ex(nullptr, "ED25519", nullptr,
                                               seed.data(), seed.size())) {}
    ~Ed25519Key() { if (key_) EVP_PKEY_free(key_); }
    Ed25519Key(const Ed25519Key&) = delete;
    Ed25519Key& operator=(const Ed25519Key&) = delete;

    bool valid() const { return key_ != nullptr; }

    std::string public_key_hex() const {
        std::array<std::uint8_t, 32> pub{};
        std::size_t len = pub.size();
        if (!key_ || EVP_PKEY_get_raw_public_key(key_, pub.data(), &len) != 1 ||
            len != pub.size()) {
            return {};
        }
        return to_hex(pub.data(), pub.size());
    }

    std::string sign_hex(const std::string& message) const {
        if (!key_) return {};
        EVP_MD_CTX* ctx = EVP_MD_CTX_new();
        std::array<std::uint8_t, 64> sig{};
        bool ok = false;
        if (ctx) {
            std::size_t sig_len = sig.size();
            ok = EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, key_) == 1 &&
                 EVP_DigestSign(ctx, sig.data(), &sig_len,
                                reinterpret_cast<const std::uint8_t*>(message.data()),
                                message.size()) == 1 &&
                 sig_len == sig.size();
            EVP_MD_CTX_free(ctx);
        }
        return ok ? to_hex(sig.data(), sig.size()) : std::string{};
    }

private:
    EVP_PKEY* key_ = nullptr;
};

} // namespace

MarketIndexBuilder::MarketIndexBuilder(std::string publisher_id)
    : publisher_id_(std::move(publisher_id)) {}

std::string MarketIndexBuilder::public_key_hex(const std::string& private_key_hex) {
    std::vector<std::uint8_t> seed;
    if (!from_hex(private_key_hex, seed) || seed.size() != 32) return {};
    Ed25519Key key(seed);
    return key.public_key_hex();
}

IndexResult MarketIndexBuilder::build(const std::vector<IndexEntry>& entries,
                                      const std::string& private_key_hex) const {
    IndexResult result;

    std::vector<std::uint8_t> seed;
    if (!from_hex(private_key_hex, seed) || seed.size() != 32) {
        result.status = ManifestStatus::kNoPublisherKey;
        result.message = "private key must be a 64-hex Ed25519 seed";
        return result;
    }
    Ed25519Key key(seed);
    if (!key.valid()) {
        result.status = ManifestStatus::kNoPublisherKey;
        result.message = "failed to derive Ed25519 key";
        return result;
    }
    result.public_key_hex = key.public_key_hex();

    if (publisher_id_.empty()) {
        result.status = ManifestStatus::kBadJson;
        result.message = "publisher id is required";
        return result;
    }

    MarketManifest manifest;
    manifest.version = kMarketManifestVersion;
    manifest.publisher_id = publisher_id_;
    manifest.publisher_public_key = result.public_key_hex;

    for (const IndexEntry& entry : entries) {
        if (entry.license.empty()) {
            result.status = ManifestStatus::kLicenseMissing;
            result.message = "license is required: " + entry.name;
            return result;
        }
        if (entry.payload_path.empty()) {
            result.status = ManifestStatus::kDownloadFailed;
            result.message = "payload path is required: " + entry.name;
            return result;
        }
        const std::string sha = sha256_file(entry.payload_path);
        if (sha.empty()) {
            result.status = ManifestStatus::kDownloadFailed;
            result.message = "payload unreadable: " + entry.name + " (" +
                             entry.payload_path + ")";
            return result;
        }

        MarketPluginEntry out;
        out.name = entry.name;
        out.version = entry.version;
        out.abi_version = entry.abi_version.empty() ? current_abi_version()
                                                    : entry.abi_version;
        out.platforms = entry.platforms.empty()
                            ? std::vector<std::string>{current_platform()}
                            : entry.platforms;
        out.license = entry.license;
        for (const std::string& perm : entry.permissions) {
            out.permissions.push_back(MarketPermission{perm});
        }
        out.url = entry.url;
        out.sha256 = sha;
        out.payload_path = entry.payload_path;
        manifest.plugins.push_back(std::move(out));
    }

    const std::string canonical = canonical_manifest_bytes(manifest);
    manifest.signature = key.sign_hex(canonical);
    if (manifest.signature.empty()) {
        result.status = ManifestStatus::kBadSignature;
        result.message = "signing failed";
        return result;
    }

    // Emit the index in the verifier's input shape: "version" is the string
    // "1" (the canonical/signature uses the numeric form), every field is a
    // string, and json escapes anything unusual in names or paths.
    nlohmann::json doc;
    doc["version"] = "1";
    doc["publisher_id"] = manifest.publisher_id;
    doc["publisher_public_key"] = manifest.publisher_public_key;
    doc["signature"] = manifest.signature;
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& p : manifest.plugins) {
        nlohmann::json e;
        e["name"] = p.name;
        e["version"] = p.version;
        e["abi_version"] = p.abi_version;
        e["platforms"] = p.platforms;
        e["license"] = p.license;
        nlohmann::json perms = nlohmann::json::array();
        for (const auto& perm : p.permissions) perms.push_back(perm.name);
        e["permissions"] = perms;
        e["url"] = p.url;
        e["sha256"] = p.sha256;
        e["payload_path"] = p.payload_path;
        arr.push_back(e);
    }
    doc["plugins"] = arr;
    result.index_json = doc.dump();
    result.status = ManifestStatus::kOk;
    return result;
}

} // namespace falcon::drives
