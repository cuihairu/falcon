/**
 * @file market_updater_test.cpp
 * @brief PLUGIN-MARKET-001 (slice 2): independent updater with a mock index
 *
 * The updater is verified end-to-end without any network: an injected fetch
 * function serves a signed index and plugin payloads out of memory, while the
 * real `MarketInstaller` stages, hashes and promotes. Each test gets its own
 * temporary plugin/quarantine directory.
 */

#include <falcon/drives/market_updater.hpp>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

#include <gtest/gtest.h>

namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;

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

/// SHA-256 of a byte buffer, lowercase hex (OpenSSL EVP one-shot).
std::string sha256_bytes(const std::string& data) {
    std::array<std::uint8_t, 32> digest{};
    unsigned int len = digest.size();
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) return {};
    const bool ok = EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1 &&
                    EVP_DigestUpdate(ctx, data.data(), data.size()) == 1 &&
                    EVP_DigestFinal_ex(ctx, digest.data(), &len) == 1;
    EVP_MD_CTX_free(ctx);
    if (!ok || len != digest.size()) return {};
    return hex_of(digest.data(), digest.size());
}

struct PluginSpec {
    std::string name;
    std::string version;
    std::string filename;
    std::string bytes;
    std::string url;          // empty => local payload_path
    std::string local_path;   // set when url is empty
};

/// Builds a signed index + the mock fetch table for the given plugins.
struct MarketFixture {
    fs::path root;
    std::array<std::uint8_t, 32> seed;
    std::map<std::string, std::string> fetch_table;  // url -> body
    std::string index_url = "https://market.example.test/index.json";
    std::string index_text;

    explicit MarketFixture(std::vector<PluginSpec> plugins) {
        root = fs::temp_directory_path() /
            ("falcon-updater-" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(root);

        seed = seed_from("publisher-seed-updater-0123456789");
        std::array<std::uint8_t, 32> pub{};
        ed25519_keypair(seed, pub);

        json doc;
        doc["version"] = "1";
        doc["publisher_id"] = "falcon-test";
        doc["publisher_public_key"] = hex_of(pub.data(), pub.size());
        doc["plugins"] = json::array();

        falcon::drives::MarketManifest draft;
        draft.version = falcon::drives::kMarketManifestVersion;
        draft.publisher_id = doc["publisher_id"];
        draft.publisher_public_key = doc["publisher_public_key"];

        for (const PluginSpec& spec : plugins) {
            json item;
            item["name"] = spec.name;
            item["version"] = spec.version;
            item["abi_version"] = falcon::drives::current_abi_version();
            item["platforms"] = json::array({falcon::drives::current_platform()});
            item["license"] = "Apache-2.0";
            item["permissions"] = json::array({"network"});
            item["url"] = spec.url;
            item["sha256"] = sha256_bytes(spec.bytes);
            item["payload_path"] = spec.url.empty() ? spec.local_path
                                                    : (root / spec.filename).string();
            doc["plugins"].push_back(item);

            if (!spec.url.empty()) {
                // Remote payloads live in the fetch table; the staged name the
                // updater hands to the installer comes from payload_path.
                fetch_table[spec.url] = spec.bytes;
            } else {
                std::ofstream out(spec.local_path, std::ios::binary);
                out << spec.bytes;
            }

            falcon::drives::MarketPluginEntry e;
            e.name = spec.name;
            e.version = spec.version;
            e.abi_version = item["abi_version"];
            e.license = "Apache-2.0";
            e.url = spec.url;
            e.sha256 = item["sha256"];
            e.payload_path = item["payload_path"];
            e.platforms.push_back(falcon::drives::current_platform());
            e.permissions.push_back({std::string("network")});
            draft.plugins.push_back(std::move(e));
        }

        doc["signature"] = ed25519_sign(
            seed, falcon::drives::canonical_manifest_bytes(draft));
        index_text = doc.dump();
        fetch_table[index_url] = index_text;
    }

    ~MarketFixture() { std::filesystem::remove_all(root); }

    falcon::drives::MarketFetchFn fetch() {
        return [table = fetch_table](const std::string& url) -> std::string {
            const auto it = table.find(url);
            return it == table.end() ? std::string{} : it->second;
        };
    }

    falcon::drives::MarketInstaller installer() {
        return falcon::drives::MarketInstaller(
            (root / "plugins").string(), (root / "quarantine").string());
    }
};

TEST(MarketUpdater, InstallsEveryPluginFromSignedIndex) {
    MarketFixture fixture({
        {"alpha", "1.0.0", "alpha.dll", "alpha-bytes-v1", "https://cdn.example.test/alpha.dll", {}},
        {"beta", "2.1.0", "beta.dll", "beta-bytes-v2", "https://cdn.example.test/beta.dll", {}},
    });

    auto installer = fixture.installer();
    falcon::drives::MarketUpdater updater(installer, fixture.fetch());
    const falcon::drives::UpdateReport report = updater.run(fixture.index_url);

    ASSERT_EQ(falcon::drives::ManifestStatus::kOk, report.status);
    EXPECT_FALSE(report.partial);
    ASSERT_EQ(report.installed_paths.size(), 2u);
    for (const std::string& path : report.installed_paths) {
        EXPECT_TRUE(fs::exists(path)) << path;
    }
    EXPECT_TRUE(fs::exists(installer.record_path()));
    // Staged downloads are cleaned up after the install.
    const fs::path incoming = fs::path(installer.record_path()).parent_path() / ".incoming";
    EXPECT_TRUE(!fs::exists(incoming) || fs::is_empty(incoming));
}

TEST(MarketUpdater, TamperedIndexRejectsAndInstallsNothing) {
    MarketFixture fixture({
        {"alpha", "1.0.0", "alpha.dll", "alpha-bytes-v1", "https://cdn.example.test/alpha.dll", {}},
    });
    auto table = fixture.fetch_table;
    // Rewriting a content field invalidates the publisher signature, which
    // canonicalizes and verifies the parsed manifest rather than the raw text.
    json tampered = json::parse(table[fixture.index_url]);
    tampered["publisher_id"] = "attacker";
    table[fixture.index_url] = tampered.dump();

    auto installer = fixture.installer();
    falcon::drives::MarketUpdater updater(
        installer, [table](const std::string& url) -> std::string {
            const auto it = table.find(url);
            return it == table.end() ? std::string{} : it->second;
        });
    const falcon::drives::UpdateReport report = updater.run(fixture.index_url);

    EXPECT_NE(falcon::drives::ManifestStatus::kOk, report.status);
    EXPECT_TRUE(report.installed_paths.empty());
    EXPECT_TRUE(report.failures.empty());
    EXPECT_TRUE(!fs::exists(fixture.root / "plugins") ||
                fs::is_empty(fixture.root / "plugins"));
}

TEST(MarketUpdater, IndexFetchFailureReportsDownloadFailed) {
    MarketFixture fixture({
        {"alpha", "1.0.0", "alpha.dll", "alpha-bytes-v1", "https://cdn.example.test/alpha.dll", {}},
    });

    auto installer = fixture.installer();
    falcon::drives::MarketUpdater updater(
        installer, [](const std::string&) -> std::string { return {}; });
    const falcon::drives::UpdateReport report = updater.run(fixture.index_url);

    EXPECT_EQ(falcon::drives::ManifestStatus::kDownloadFailed, report.status);
    ASSERT_EQ(report.failures.size(), 1u);
    EXPECT_TRUE(report.installed_paths.empty());
}

TEST(MarketUpdater, PayloadDownloadFailureIsPerPlugin) {
    MarketFixture fixture({
        {"alpha", "1.0.0", "alpha.dll", "alpha-bytes-v1", "https://cdn.example.test/alpha.dll", {}},
        {"broken", "9.9.9", "broken.dll", "broken-bytes", "https://cdn.example.test/broken.dll", {}},
    });
    auto table = fixture.fetch_table;
    table.erase("https://cdn.example.test/broken.dll");  // CDN has no such file

    auto installer = fixture.installer();
    falcon::drives::MarketUpdater updater(
        installer, [table](const std::string& url) -> std::string {
            const auto it = table.find(url);
            return it == table.end() ? std::string{} : it->second;
        });
    const falcon::drives::UpdateReport report = updater.run(fixture.index_url);

    EXPECT_EQ(falcon::drives::ManifestStatus::kOk, report.status);
    EXPECT_TRUE(report.partial);
    ASSERT_EQ(report.installed_paths.size(), 1u);
    ASSERT_EQ(report.failures.size(), 1u);
    EXPECT_NE(report.failures.front().find("broken"), std::string::npos);
    EXPECT_TRUE(fs::exists((fixture.root / "plugins" / "alpha.dll").string()));
}

TEST(MarketUpdater, ShaMismatchBlocksPluginButNotOthers) {
    MarketFixture fixture({
        {"alpha", "1.0.0", "alpha.dll", "alpha-bytes-v1", "https://cdn.example.test/alpha.dll", {}},
        {"tampered", "1.0.1", "tampered.dll", "tampered-bytes", "https://cdn.example.test/tampered.dll", {}},
    });
    auto table = fixture.fetch_table;
    table["https://cdn.example.test/tampered.dll"] = "replaced-by-attacker";

    auto installer = fixture.installer();
    falcon::drives::MarketUpdater updater(
        installer, [table](const std::string& url) -> std::string {
            const auto it = table.find(url);
            return it == table.end() ? std::string{} : it->second;
        });
    const falcon::drives::UpdateReport report = updater.run(fixture.index_url);

    EXPECT_TRUE(report.partial);
    ASSERT_EQ(report.installed_paths.size(), 1u);
    ASSERT_EQ(report.failures.size(), 1u);
    EXPECT_NE(report.failures.front().find("sha256"), std::string::npos);
    // The tampered payload never reaches the live plugin directory.
    EXPECT_FALSE(fs::exists((fixture.root / "plugins" / "tampered.dll").string()));
}

TEST(MarketUpdater, LocalPayloadPathStillInstalls) {
    const fs::path scratch = fs::temp_directory_path() /
        ("falcon-updater-local-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(scratch);
    const std::string local_payload = (scratch / "local-plugin.dll").string();

    MarketFixture fixture({
        {"local", "3.0.0", "local-plugin.dll", "local-bytes", {}, local_payload},
    });

    auto installer = fixture.installer();
    falcon::drives::MarketUpdater updater(installer, fixture.fetch());
    const falcon::drives::UpdateReport report = updater.run(fixture.index_url);

    ASSERT_EQ(falcon::drives::ManifestStatus::kOk, report.status);
    EXPECT_FALSE(report.partial);
    ASSERT_EQ(report.installed_paths.size(), 1u);
    EXPECT_TRUE(fs::exists((fixture.root / "plugins" / "local-plugin.dll").string()));
    // The local source file is not moved or deleted: the installer copies it.
    EXPECT_TRUE(fs::exists(local_payload));

    fs::remove_all(scratch);
}

TEST(MarketUpdater, VerifyIndexOnlyDoesNotInstall) {
    MarketFixture fixture({
        {"alpha", "1.0.0", "alpha.dll", "alpha-bytes-v1", "https://cdn.example.test/alpha.dll", {}},
    });

    auto installer = fixture.installer();
    falcon::drives::MarketUpdater updater(installer, fixture.fetch());
    EXPECT_EQ(falcon::drives::ManifestStatus::kOk, updater.verify_index(fixture.index_url));

    // Verification alone must not stage or install anything.
    EXPECT_TRUE(!fs::exists(fixture.root / "plugins") ||
                fs::is_empty(fixture.root / "plugins"));
}

} // namespace
