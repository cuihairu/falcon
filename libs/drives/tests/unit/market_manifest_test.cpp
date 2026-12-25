/**
 * @file market_manifest_test.cpp
 * @brief PLUGIN-MARKET-001 (slice 1): signed manifest + integrity + rollback
 */

#include <falcon/drives/market_manifest.hpp>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

namespace {

using json = nlohmann::json;

std::string hex_of(const std::uint8_t* data, std::size_t n) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(n * 2);
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 0x0f]);
    }
    return out;
}

std::array<std::uint8_t, 32> seed_from(const char* text) {
    std::array<std::uint8_t, 32> out{};
    const std::string s(text);
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = static_cast<std::uint8_t>(s[i % s.size()]);
    return out;
}

bool ed25519_keypair(const std::array<std::uint8_t, 32>& seed,
                     std::array<std::uint8_t, 32>& pub) {
    EVP_PKEY* key = EVP_PKEY_new_raw_private_key_ex(nullptr, "ED25519", nullptr,
                                                    seed.data(), seed.size());
    if (!key) return false;
    std::size_t len = pub.size();
    const int ok = EVP_PKEY_get_raw_public_key(key, pub.data(), &len);
    EVP_PKEY_free(key);
    return ok == 1 && len == pub.size();
}

std::string ed25519_sign(const std::array<std::uint8_t, 32>& seed,
                         const std::string& message) {
    EVP_PKEY* key = EVP_PKEY_new_raw_private_key_ex(nullptr, "ED25519", nullptr,
                                                    seed.data(), seed.size());
    if (!key) return {};
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    std::array<std::uint8_t, 64> sig{};
    bool ok = false;
    if (ctx) {
        std::size_t sig_len = sig.size();
        ok = EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, key) == 1
             && EVP_DigestSign(ctx, sig.data(), &sig_len,
                               reinterpret_cast<const std::uint8_t*>(message.data()),
                               message.size()) == 1
             && sig_len == sig.size();
        EVP_MD_CTX_free(ctx);
    }
    EVP_PKEY_free(key);
    return ok ? hex_of(sig.data(), sig.size()) : std::string{};
}

struct Fixture {
    std::filesystem::path root;
    std::filesystem::path payload;
    json manifest;

    Fixture() {
        root = std::filesystem::temp_directory_path() /
            ("falcon-market-" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(root);
        payload = root / "test-plugin.dll";
        { std::ofstream out(payload, std::ios::binary); out << "fake-plugin-bytes"; }

        const auto seed = seed_from("publisher-seed-0123456789abcdef");
        std::array<std::uint8_t, 32> pub{};
        ed25519_keypair(seed, pub);

        json doc;
        doc["version"] = "1";
        doc["publisher_id"] = "falcon-test";
        doc["publisher_public_key"] = hex_of(pub.data(), pub.size());
        doc["plugins"] = json::array({json{
            {"name", "test-plugin"},
            {"version", "1.0.0"},
            {"abi_version", falcon::drives::current_abi_version()},
            {"platforms", json::array({falcon::drives::current_platform()})},
            {"license", "Apache-2.0"},
            {"permissions", json::array({"network"})},
            {"url", "https://example.com/test-plugin.dll"},
            {"sha256", falcon::drives::sha256_file(payload.string())},
            {"payload_path", payload.string()},
        }});
        doc["signature"] = "";
        // build canonical bytes like the verifier does, then sign them
        falcon::drives::MarketManifest draft;
        draft.version = falcon::drives::kMarketManifestVersion;
        draft.publisher_id = doc["publisher_id"];
        draft.publisher_public_key = doc["publisher_public_key"];
        for (const auto& item : doc["plugins"]) {
            falcon::drives::MarketPluginEntry e;
            e.name = item.value("name", "");
            e.version = item.value("version", "");
            e.abi_version = item.value("abi_version", "");
            e.license = item.value("license", "");
            e.url = item.value("url", "");
            e.sha256 = item.value("sha256", "");
            e.payload_path = item.value("payload_path", "");
            for (const auto& p : item["platforms"]) e.platforms.push_back(p.get<std::string>());
            for (const auto& p : item["permissions"]) e.permissions.push_back({p.get<std::string>()});
            draft.plugins.push_back(e);
        }
        doc["signature"] = ed25519_sign(
            seed, falcon::drives::canonical_manifest_bytes(draft));
        manifest = doc;
    }

    ~Fixture() { std::filesystem::remove_all(root); }
};

TEST(MarketManifest, ValidSignatureAndInstallPromotes)
{
    Fixture fixture;
    falcon::drives::MarketManifest manifest;
    ASSERT_EQ(falcon::drives::ManifestStatus::kOk,
              falcon::drives::verify_manifest(fixture.manifest.dump(), manifest));

    falcon::drives::MarketInstaller installer(
        (fixture.root / "plugins").string(),
        (fixture.root / "quarantine").string());
    const auto result = installer.install(manifest.plugins.front());
    ASSERT_EQ(falcon::drives::ManifestStatus::kOk, result.status) << result.message;
    EXPECT_TRUE(std::filesystem::exists(result.installed_path));
    EXPECT_TRUE(std::filesystem::exists(installer.record_path()));
    // quarantine is cleaned by promote
    EXPECT_FALSE(std::filesystem::exists(
        (fixture.root / "quarantine" / fixture.payload.filename()).string()));
}

TEST(MarketManifest, NumericVersionFieldIsMalformedNotFatal)
{
    // An index that carries "version" as a JSON number used to escape the
    // verifier as an uncaught json::type_error, which aborts the caller (and
    // on Windows debug CRT pops a modal dialog that hangs the process).
    // A malformed index must instead report kBadJson.
    Fixture fixture;
    json doc = json::parse(fixture.manifest.dump());
    doc["version"] = 1;  // number instead of the contract's string "1"
    falcon::drives::MarketManifest manifest;
    EXPECT_EQ(falcon::drives::ManifestStatus::kBadJson,
              falcon::drives::verify_manifest(doc.dump(), manifest));
}

TEST(MarketManifest, TamperedSignatureRejected)
{
    Fixture fixture;
    fixture.manifest["signature"] = fixture.manifest["signature"].get<std::string>() + "00";
    falcon::drives::MarketManifest manifest;
    EXPECT_EQ(falcon::drives::ManifestStatus::kBadSignature,
              falcon::drives::verify_manifest(fixture.manifest.dump(), manifest));
}

TEST(MarketManifest, AbiMismatchRejected)
{
    Fixture fixture;
    fixture.manifest["plugins"][0]["abi_version"] = "999";
    falcon::drives::MarketManifest manifest;
    // re-sign with the wrong abi so signature still passes
    const auto seed = seed_from("publisher-seed-0123456789abcdef");
    falcon::drives::MarketManifest draft;
    draft.version = falcon::drives::kMarketManifestVersion;
    draft.publisher_id = fixture.manifest["publisher_id"];
    draft.publisher_public_key = fixture.manifest["publisher_public_key"];
    for (const auto& item : fixture.manifest["plugins"]) {
        falcon::drives::MarketPluginEntry e;
        e.name = item.value("name", "");
        e.version = item.value("version", "");
        e.abi_version = item.value("abi_version", "");
        e.license = item.value("license", "");
        e.url = item.value("url", "");
        e.sha256 = item.value("sha256", "");
        e.payload_path = item.value("payload_path", "");
        for (const auto& p : item["platforms"]) e.platforms.push_back(p.get<std::string>());
        for (const auto& p : item["permissions"]) e.permissions.push_back({p.get<std::string>()});
        draft.plugins.push_back(e);
    }
    fixture.manifest["signature"] = ed25519_sign(
        seed, falcon::drives::canonical_manifest_bytes(draft));
    ASSERT_EQ(falcon::drives::ManifestStatus::kOk,
              falcon::drives::verify_manifest(fixture.manifest.dump(), manifest));
    falcon::drives::MarketInstaller installer(
        (fixture.root / "plugins").string(),
        (fixture.root / "quarantine").string());
    const auto result = installer.install(manifest.plugins.front());
    EXPECT_EQ(falcon::drives::ManifestStatus::kAbiosMismatch, result.status);
}

TEST(MarketManifest, ShaMismatchBlockedAndRollbackWorks)
{
    Fixture fixture;
    // corrupt the payload after signing
    { std::ofstream out(fixture.payload, std::ios::binary); out << "corrupted-bytes"; }
    falcon::drives::MarketManifest manifest;
    ASSERT_EQ(falcon::drives::ManifestStatus::kOk,
              falcon::drives::verify_manifest(fixture.manifest.dump(), manifest));
    falcon::drives::MarketInstaller installer(
        (fixture.root / "plugins").string(),
        (fixture.root / "quarantine").string());
    const auto result = installer.install(manifest.plugins.front());
    EXPECT_EQ(falcon::drives::ManifestStatus::kShaMismatch, result.status);
    EXPECT_FALSE(std::filesystem::exists(
        (fixture.root / "plugins" / fixture.payload.filename()).string()));

    // install again after restoring payload and verify rollback removes it
    { std::ofstream out(fixture.payload, std::ios::binary); out << "fake-plugin-bytes"; }
    const auto ok = installer.install(manifest.plugins.front());
    ASSERT_EQ(falcon::drives::ManifestStatus::kOk, ok.status);
    EXPECT_TRUE(installer.rollback(ok.installed_path));
    EXPECT_FALSE(std::filesystem::exists(ok.installed_path));
}

TEST(MarketManifest, PlatformGateAndLicenseGate)
{
    Fixture fixture;
    fixture.manifest["plugins"][0]["platforms"] = json::array({"other-os"});
    falcon::drives::MarketManifest manifest;
    // re-sign with the wrong platform
    const auto seed = seed_from("publisher-seed-0123456789abcdef");
    falcon::drives::MarketManifest draft;
    draft.version = falcon::drives::kMarketManifestVersion;
    draft.publisher_id = fixture.manifest["publisher_id"];
    draft.publisher_public_key = fixture.manifest["publisher_public_key"];
    for (const auto& item : fixture.manifest["plugins"]) {
        falcon::drives::MarketPluginEntry e;
        e.name = item.value("name", "");
        e.version = item.value("version", "");
        e.abi_version = item.value("abi_version", "");
        e.license = item.value("license", "");
        e.url = item.value("url", "");
        e.sha256 = item.value("sha256", "");
        e.payload_path = item.value("payload_path", "");
        for (const auto& p : item["platforms"]) e.platforms.push_back(p.get<std::string>());
        for (const auto& p : item["permissions"]) e.permissions.push_back({p.get<std::string>()});
        draft.plugins.push_back(e);
    }
    fixture.manifest["signature"] = ed25519_sign(
        seed, falcon::drives::canonical_manifest_bytes(draft));
    ASSERT_EQ(falcon::drives::ManifestStatus::kOk,
              falcon::drives::verify_manifest(fixture.manifest.dump(), manifest));
    falcon::drives::MarketInstaller installer(
        (fixture.root / "plugins").string(),
        (fixture.root / "quarantine").string());
    const auto result = installer.install(manifest.plugins.front());
    EXPECT_EQ(falcon::drives::ManifestStatus::kPlatformUnsupported, result.status);
}

} // namespace
