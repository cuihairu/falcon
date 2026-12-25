/**
 * @file market_index_test.cpp
 * @brief PLUGIN-MARKET-001 (slice 3): publisher-side signed index builder
 *
 * Verifies the full publisher -> updater -> installer loop offline: an index
 * built and signed here must verify with `verify_manifest`, must install
 * through `MarketInstaller`, and must drive the independent updater end to
 * end. Payload tampering after signing must be caught by the integrity gate.
 */

#include <falcon/drives/market_index.hpp>
#include <falcon/drives/market_updater.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

namespace {

namespace fs = std::filesystem;

std::string hex_seed(const char* text) {
    static const char* digits = "0123456789abcdef";
    const std::string s(text);
    std::string out;
    out.reserve(64);
    for (std::size_t i = 0; i < 32; ++i) {
        const unsigned char b = static_cast<unsigned char>(s[i % s.size()]);
        out.push_back(digits[b >> 4]);
        out.push_back(digits[b & 0x0f]);
    }
    return out;
}

struct IndexFixture {
    fs::path root;
    std::string seed;

    IndexFixture() {
        root = fs::temp_directory_path() /
            ("falcon-index-" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(root);
        seed = hex_seed("publisher-seed-index-builder");
    }

    ~IndexFixture() { fs::remove_all(root); }

    std::string make_payload(const std::string& filename,
                             const std::string& bytes) {
        const fs::path path = root / filename;
        std::ofstream out(path, std::ios::binary);
        out << bytes;
        return path.string();
    }

    falcon::drives::IndexEntry entry(const std::string& name,
                                     const std::string& payload_path) {
        falcon::drives::IndexEntry e;
        e.name = name;
        e.version = "1.0.0";
        e.license = "Apache-2.0";
        e.permissions = {"network"};
        e.payload_path = payload_path;
        return e;
    }

    falcon::drives::MarketInstaller installer() {
        return falcon::drives::MarketInstaller(
            (root / "plugins").string(), (root / "quarantine").string());
    }
};

TEST(MarketIndex, BuiltIndexVerifiesAndInstallsThroughTheWholeChain) {
    IndexFixture fixture;
    falcon::drives::MarketIndexBuilder builder("falcon-test-publisher");

    std::vector<falcon::drives::IndexEntry> entries;
    entries.push_back(fixture.entry("alpha", fixture.make_payload("alpha.dll", "alpha-bytes")));
    entries.push_back(fixture.entry("beta", fixture.make_payload("beta.dll", "beta-bytes")));

    const falcon::drives::IndexResult built = builder.build(entries, fixture.seed);
    ASSERT_EQ(falcon::drives::ManifestStatus::kOk, built.status) << built.message;
    EXPECT_EQ(built.public_key_hex,
              falcon::drives::MarketIndexBuilder::public_key_hex(fixture.seed));

    // 1. The emitted index verifies against the manifest gates.
    falcon::drives::MarketManifest manifest;
    ASSERT_EQ(falcon::drives::ManifestStatus::kOk,
              falcon::drives::verify_manifest(built.index_json, manifest));
    ASSERT_EQ(manifest.plugins.size(), 2u);
    EXPECT_EQ(manifest.publisher_id, "falcon-test-publisher");

    // 2. The independent updater installs everything from it.
    auto installer = fixture.installer();
    falcon::drives::MarketUpdater updater(
        installer, [json = built.index_json](const std::string& url) {
            return url == "file://index" ? json : std::string{};
        });
    const falcon::drives::UpdateReport report = updater.run("file://index");
    ASSERT_EQ(falcon::drives::ManifestStatus::kOk, report.status);
    EXPECT_FALSE(report.partial);
    ASSERT_EQ(report.installed_paths.size(), 2u);
    for (const std::string& path : report.installed_paths) {
        EXPECT_TRUE(fs::exists(path)) << path;
    }
}

TEST(MarketIndex, PayloadTamperedAfterSigningIsCaughtByIntegrityGate) {
    IndexFixture fixture;
    falcon::drives::MarketIndexBuilder builder("falcon-test-publisher");

    const std::string payload = fixture.make_payload("tampered.dll", "original-bytes");
    std::vector<falcon::drives::IndexEntry> entries;
    entries.push_back(fixture.entry("tampered", payload));
    const falcon::drives::IndexResult built = builder.build(entries, fixture.seed);
    ASSERT_EQ(falcon::drives::ManifestStatus::kOk, built.status) << built.message;

    // An attacker swaps the payload after the index was signed.
    { std::ofstream out(payload, std::ios::binary | std::ios::trunc); out << "swapped"; }

    // Signature still verifies (it binds metadata, not the bytes), but the
    // integrity gate must stop the install.
    falcon::drives::MarketManifest manifest;
    ASSERT_EQ(falcon::drives::ManifestStatus::kOk,
              falcon::drives::verify_manifest(built.index_json, manifest));

    auto installer = fixture.installer();
    falcon::drives::MarketUpdater updater(
        installer, [json = built.index_json](const std::string& url) {
            return url == "file://index" ? json : std::string{};
        });
    const falcon::drives::UpdateReport report = updater.run("file://index");
    EXPECT_TRUE(report.partial);
    EXPECT_TRUE(report.installed_paths.empty());
    ASSERT_EQ(report.failures.size(), 1u);
    EXPECT_NE(report.failures.front().find("sha256"), std::string::npos);
    EXPECT_FALSE(fs::exists((fixture.root / "plugins" / "tampered.dll").string()));
}

TEST(MarketIndex, MissingPayloadFailsBuild) {
    IndexFixture fixture;
    falcon::drives::MarketIndexBuilder builder("falcon-test-publisher");

    std::vector<falcon::drives::IndexEntry> entries;
    entries.push_back(fixture.entry("ghost", (fixture.root / "no-such.dll").string()));
    const falcon::drives::IndexResult built = builder.build(entries, fixture.seed);
    EXPECT_EQ(falcon::drives::ManifestStatus::kDownloadFailed, built.status);
    EXPECT_NE(built.message.find("ghost"), std::string::npos);
    EXPECT_TRUE(built.index_json.empty());
}

TEST(MarketIndex, MissingLicenseFailsBuild) {
    IndexFixture fixture;
    falcon::drives::MarketIndexBuilder builder("falcon-test-publisher");

    falcon::drives::IndexEntry e = fixture.entry(
        "unlicensed", fixture.make_payload("x.dll", "x"));
    e.license.clear();
    const falcon::drives::IndexResult built = builder.build({e}, fixture.seed);
    EXPECT_EQ(falcon::drives::ManifestStatus::kLicenseMissing, built.status);
}

TEST(MarketIndex, MalformedPrivateKeyRejected) {
    IndexFixture fixture;
    falcon::drives::MarketIndexBuilder builder("falcon-test-publisher");

    EXPECT_EQ("", falcon::drives::MarketIndexBuilder::public_key_hex("deadbeef"));

    std::vector<falcon::drives::IndexEntry> entries;
    entries.push_back(fixture.entry("alpha", fixture.make_payload("alpha.dll", "a")));
    const falcon::drives::IndexResult built = builder.build(entries, "not-a-key");
    EXPECT_EQ(falcon::drives::ManifestStatus::kNoPublisherKey, built.status);
    EXPECT_TRUE(built.index_json.empty());
}

TEST(MarketIndex, DefaultsAreFilledForAbiAndPlatform) {
    IndexFixture fixture;
    falcon::drives::MarketIndexBuilder builder("falcon-test-publisher");

    falcon::drives::IndexEntry e = fixture.entry(
        "defaults", fixture.make_payload("defaults.dll", "d"));
    const falcon::drives::IndexResult built = builder.build({e}, fixture.seed);
    ASSERT_EQ(falcon::drives::ManifestStatus::kOk, built.status) << built.message;

    falcon::drives::MarketManifest manifest;
    ASSERT_EQ(falcon::drives::ManifestStatus::kOk,
              falcon::drives::verify_manifest(built.index_json, manifest));
    ASSERT_EQ(manifest.plugins.size(), 1u);
    EXPECT_EQ(manifest.plugins.front().abi_version,
              falcon::drives::current_abi_version());
    ASSERT_EQ(manifest.plugins.front().platforms.size(), 1u);
    EXPECT_EQ(manifest.plugins.front().platforms.front(),
              falcon::drives::current_platform());
}

} // namespace
