/**
 * @file market_install_service_test.cpp
 * @brief MarketInstallService regression (PLUGIN-MARKET-001)
 *
 * The service is Qt-free: these tests build a signed index with
 * MarketIndexBuilder and drive installs through the gate seam the page uses
 * for the permission dialog. No network is involved — indexes are local
 * files, exactly what the file-picker flow hands over.
 */

#include "services/market_install_service.hpp"

#include <falcon/drives/market_index.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

namespace falcon::desktop {
namespace {

namespace fs = std::filesystem;

std::string hex_seed(const char* text) {
    const std::string s(text);
    std::string out;
    out.reserve(64);
    for (std::size_t i = 0; i < 32; ++i) {
        const unsigned char b = static_cast<unsigned char>(s[i % s.size()]);
        out.push_back("0123456789abcdef"[b >> 4]);
        out.push_back("0123456789abcdef"[b & 0x0f]);
    }
    return out;
}

struct Fixture {
    fs::path root;
    std::string seed = hex_seed("desktop-market-seed-0123456");

    Fixture() {
        root = fs::temp_directory_path() /
            ("falcon-desktop-market-" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(root);
    }
    ~Fixture() { fs::remove_all(root); }

    std::string make_payload(const std::string& name, const std::string& bytes) {
        const fs::path path = root / (name + ".dll");
        std::ofstream out(path, std::ios::binary);
        out << bytes;
        return path.string();
    }

    std::string build_index(std::vector<std::pair<std::string, std::string>> plugins) {
        falcon::drives::MarketIndexBuilder builder("desktop-test-publisher");
        std::vector<falcon::drives::IndexEntry> entries;
        for (const auto& spec : plugins) {
            falcon::drives::IndexEntry e;
            e.name = spec.first;
            e.version = "1.0.0";
            e.license = "Apache-2.0";
            e.permissions = {"network"};
            e.payload_path = spec.second;
            entries.push_back(std::move(e));
        }
        const falcon::drives::IndexResult built = builder.build(entries, seed);
        if (built.status != falcon::drives::ManifestStatus::kOk) return {};
        const fs::path index = root / "index.json";
        std::ofstream out(index, std::ios::binary);
        out << built.index_json;
        return index.string();
    }

    MarketInstallService service() {
        return MarketInstallService(
            (root / "plugins").string(), (root / "quarantine").string());
    }
};

TEST(MarketInstallService, InstallsEveryPluginWithApprovingGate) {
    Fixture fixture;
    const std::string index = fixture.build_index(
        {{"alpha", fixture.make_payload("alpha", "alpha-bytes")}});
    ASSERT_FALSE(index.empty());

    auto svc = fixture.service();
    const MarketInstallOutcome outcome = svc.install_from_index(
        index, [](const falcon::drives::MarketPluginEntry&,
                  const std::string&) { return true; });

    EXPECT_TRUE(outcome.index_verified);
    EXPECT_EQ(outcome.status, "ok");
    ASSERT_EQ(outcome.installed_paths.size(), 1u);
    EXPECT_TRUE(fs::exists(outcome.installed_paths.front()));
    EXPECT_TRUE(outcome.failures.empty());
}

TEST(MarketInstallService, DeniedPluginIsBlockedOthersInstall) {
    Fixture fixture;
    const std::string index = fixture.build_index(
        {{"alpha", fixture.make_payload("alpha", "alpha-bytes")},
         {"beta", fixture.make_payload("beta", "beta-bytes")}});
    ASSERT_FALSE(index.empty());

    auto svc = fixture.service();
    const MarketInstallOutcome outcome = svc.install_from_index(
        index, [](const falcon::drives::MarketPluginEntry& entry,
                  const std::string&) { return entry.name == "alpha"; });

    EXPECT_TRUE(outcome.index_verified);
    ASSERT_EQ(outcome.installed_paths.size(), 1u);
    ASSERT_EQ(outcome.failures.size(), 1u);
    EXPECT_NE(outcome.failures.front().find("beta"), std::string::npos);
    EXPECT_NE(outcome.failures.front().find("permission denied"),
              std::string::npos);
    EXPECT_TRUE(fs::exists((fixture.root / "plugins" / "alpha.dll").string()));
    EXPECT_FALSE(fs::exists((fixture.root / "plugins" / "beta.dll").string()));
}

TEST(MarketInstallService, TamperedIndexIsRejected) {
    Fixture fixture;
    const std::string index = fixture.build_index(
        {{"alpha", fixture.make_payload("alpha", "alpha-bytes")}});
    ASSERT_FALSE(index.empty());

    // Rewriting a signed field invalidates the publisher signature.
    std::ifstream in(index, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    in.close();
    const auto pos = text.find("desktop-test-publisher");
    ASSERT_NE(pos, std::string::npos);
    text.replace(pos, 7, "mallory");
    { std::ofstream out(index, std::ios::binary | std::ios::trunc); out << text; }

    auto svc = fixture.service();
    const MarketInstallOutcome outcome = svc.install_from_index(
        index, [](const falcon::drives::MarketPluginEntry&,
                  const std::string&) { return true; });

    EXPECT_FALSE(outcome.index_verified);
    EXPECT_EQ(outcome.status, "bad-signature");
    EXPECT_TRUE(outcome.installed_paths.empty());
}

TEST(MarketInstallService, MissingIndexFileFailsAsDownload) {
    Fixture fixture;
    auto svc = fixture.service();
    const MarketInstallOutcome outcome = svc.install_from_index(
        (fixture.root / "no-such.json").string(),
        [](const falcon::drives::MarketPluginEntry&,
           const std::string&) { return true; });

    EXPECT_FALSE(outcome.index_verified);
    EXPECT_EQ(outcome.status, "download-failed");
    EXPECT_TRUE(outcome.installed_paths.empty());
}

} // namespace
} // namespace falcon::desktop
