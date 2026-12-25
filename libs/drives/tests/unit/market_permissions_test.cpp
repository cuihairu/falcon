/**
 * @file market_permissions_test.cpp
 * @brief PLUGIN-MARKET-001 (slice 4): permission store + updater gate
 *
 * The permission layer is verified at the seams the UI and CLI will use:
 * the store's coverage/persistence semantics, and the updater consulting the
 * gate per plugin before install. Reuses the signed-index fixture helpers.
 */

#include <falcon/drives/market_permissions.hpp>
#include <falcon/drives/market_updater.hpp>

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

namespace fs = std::filesystem;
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

bool ed25519_keypair(const std::string& seed_hex,
                     std::array<std::uint8_t, 32>& pub) {
    std::vector<std::uint8_t> seed(32);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < 32; ++i) {
        const int hi = nibble(seed_hex[i * 2]);
        const int lo = nibble(seed_hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        seed[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    EVP_PKEY* key = EVP_PKEY_new_raw_private_key_ex(nullptr, "ED25519", nullptr,
                                                    seed.data(), seed.size());
    if (!key) return false;
    std::size_t len = pub.size();
    const int ok = EVP_PKEY_get_raw_public_key(key, pub.data(), &len);
    EVP_PKEY_free(key);
    return ok == 1 && len == pub.size();
}

std::string ed25519_sign(const std::string& seed_hex,
                         const std::string& message) {
    std::vector<std::uint8_t> seed(32);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < 32; ++i) {
        seed[i] = static_cast<std::uint8_t>((nibble(seed_hex[i * 2]) << 4) |
                                            nibble(seed_hex[i * 2 + 1]));
    }
    EVP_PKEY* key = EVP_PKEY_new_raw_private_key_ex(nullptr, "ED25519", nullptr,
                                                    seed.data(), seed.size());
    if (!key) return {};
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    std::array<std::uint8_t, 64> sig{};
    bool ok = false;
    if (ctx) {
        std::size_t sig_len = sig.size();
        ok = EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, key) == 1 &&
             EVP_DigestSign(ctx, sig.data(), &sig_len,
                            reinterpret_cast<const std::uint8_t*>(message.data()),
                            message.size()) == 1 &&
             sig_len == sig.size();
        EVP_MD_CTX_free(ctx);
    }
    EVP_PKEY_free(key);
    return ok ? hex_of(sig.data(), sig.size()) : std::string{};
}

/// Signed index with one or two plugins, same shape as the updater fixture.
struct SignedIndex {
    fs::path root;
    std::string seed = hex_seed("publisher-seed-permissions");
    std::string index_url = "https://market.example.test/index.json";
    std::string index_text;

    SignedIndex() {
        root = fs::temp_directory_path() /
            ("falcon-perm-" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(root);
    }

    ~SignedIndex() { fs::remove_all(root); }

    void add_plugin(json& arr, falcon::drives::MarketManifest& draft,
                    const std::string& name, const std::string& bytes,
                    std::vector<std::string> permissions) {
        const fs::path payload = root / (name + ".dll");
        { std::ofstream out(payload, std::ios::binary); out << bytes; }

        falcon::drives::MarketPluginEntry e;
        e.name = name;
        e.version = "1.0.0";
        e.abi_version = falcon::drives::current_abi_version();
        e.license = "Apache-2.0";
        e.url = "";
        e.payload_path = payload.string();
        e.platforms.push_back(falcon::drives::current_platform());
        for (auto& perm : permissions) {
            e.permissions.push_back(falcon::drives::MarketPermission{perm});
        }
        e.sha256 = falcon::drives::sha256_file(payload.string());

        json item;
        item["name"] = e.name;
        item["version"] = e.version;
        item["abi_version"] = e.abi_version;
        item["platforms"] = json::array({falcon::drives::current_platform()});
        item["license"] = e.license;
        item["permissions"] = json::array();
        for (auto& perm : permissions) item["permissions"].push_back(perm);
        item["url"] = e.url;
        item["sha256"] = e.sha256;
        item["payload_path"] = e.payload_path;
        arr.push_back(item);
        draft.plugins.push_back(std::move(e));
    }

    void build(std::vector<std::pair<std::string, std::vector<std::string>>> plugins) {
        std::array<std::uint8_t, 32> pub{};
        ed25519_keypair(seed, pub);

        json doc;
        doc["version"] = "1";
        doc["publisher_id"] = "falcon-perm-test";
        doc["publisher_public_key"] = hex_of(pub.data(), pub.size());
        json arr = json::array();

        falcon::drives::MarketManifest draft;
        draft.version = falcon::drives::kMarketManifestVersion;
        draft.publisher_id = doc["publisher_id"];
        draft.publisher_public_key = doc["publisher_public_key"];
        for (const auto& spec : plugins) {
            add_plugin(arr, draft, spec.first, spec.first + "-bytes", spec.second);
        }
        doc["plugins"] = arr;
        doc["signature"] = ed25519_sign(
            seed, falcon::drives::canonical_manifest_bytes(draft));
        index_text = doc.dump();
    }

    falcon::drives::MarketFetchFn fetch() {
        return [url = index_url, text = index_text](const std::string& u) {
            return u == url ? text : std::string{};
        };
    }
};

TEST(MarketPermissions, EmptyRequestAlwaysApprovedWithoutGrant) {
    falcon::drives::MarketPermissionStore store("no/such/dir/perms.json");
    EXPECT_TRUE(store.approved("anything", "nobody", {}));
}

TEST(MarketPermissions, ApproveCoversSubsetButNotExpansion) {
    const fs::path dir = fs::temp_directory_path() /
        ("falcon-perm-store-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const std::string path = (dir / "permissions.json").string();

    falcon::drives::MarketPermissionStore store(path);
    ASSERT_TRUE(store.approve("alpha", "pub-1", {"storage", "network"}));

    EXPECT_TRUE(store.approved("alpha", "pub-1", {"network"}));
    EXPECT_TRUE(store.approved("alpha", "pub-1", {"network", "storage"}));
    EXPECT_FALSE(store.approved("alpha", "pub-1", {"network", "ui"}));

    fs::remove_all(dir);
}

TEST(MarketPermissions, PublisherIdentityBindsGrant) {
    const fs::path dir = fs::temp_directory_path() /
        ("falcon-perm-pub-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const std::string path = (dir / "permissions.json").string();

    falcon::drives::MarketPermissionStore store(path);
    ASSERT_TRUE(store.approve("alpha", "pub-1", {"network"}));
    EXPECT_FALSE(store.approved("alpha", "pub-2", {"network"}));

    fs::remove_all(dir);
}

TEST(MarketPermissions, RevokeRemovesGrant) {
    const fs::path dir = fs::temp_directory_path() /
        ("falcon-perm-rev-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const std::string path = (dir / "permissions.json").string();

    falcon::drives::MarketPermissionStore store(path);
    ASSERT_TRUE(store.approve("alpha", "pub-1", {"network"}));
    EXPECT_TRUE(store.revoke("alpha"));
    EXPECT_FALSE(store.revoke("alpha"));
    EXPECT_FALSE(store.approved("alpha", "pub-1", {"network"}));

    fs::remove_all(dir);
}

TEST(MarketPermissions, PersistenceAcrossInstances) {
    const fs::path dir = fs::temp_directory_path() /
        ("falcon-perm-persist-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const std::string path = (dir / "permissions.json").string();

    {
        falcon::drives::MarketPermissionStore store(path);
        ASSERT_TRUE(store.approve("alpha", "pub-1", {"network", "storage"}));
    }
    {
        falcon::drives::MarketPermissionStore reopened(path);
        EXPECT_TRUE(reopened.approved("alpha", "pub-1", {"storage"}));
        const auto grants = reopened.grants();
        ASSERT_EQ(grants.size(), 1u);
        EXPECT_EQ(grants.front().permissions.size(), 2u);
    }

    fs::remove_all(dir);
}

TEST(MarketPermissions, MalformedStoreFileTreatedAsEmpty) {
    const fs::path dir = fs::temp_directory_path() /
        ("falcon-perm-bad-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const std::string path = (dir / "permissions.json").string();
    { std::ofstream out(path); out << "[[[ not json ]]"; }

    falcon::drives::MarketPermissionStore store(path);
    EXPECT_TRUE(store.grants().empty());
    EXPECT_FALSE(store.approved("alpha", "pub-1", {"network"}));

    fs::remove_all(dir);
}

TEST(MarketPermissions, GateDeniesOnlyUnapprovedPlugins) {
    SignedIndex index;
    index.build({{"approved", {"network"}}, {"stranger", {"network"}}});

    const fs::path qdir = index.root / "quarantine";
    falcon::drives::MarketInstaller installer(
        (index.root / "plugins").string(), qdir.string());
    falcon::drives::MarketUpdater updater(installer, index.fetch());

    falcon::drives::MarketPermissionStore store((qdir / "permissions.json").string());
    ASSERT_TRUE(store.approve("approved", "falcon-perm-test", {"network"}));

    updater.set_gate([&](const falcon::drives::MarketPluginEntry& entry,
                         const std::string& publisher_id) {
        std::vector<std::string> permissions;
        for (const auto& perm : entry.permissions) {
            permissions.push_back(perm.name);
        }
        return store.approved(entry.name, publisher_id, permissions);
    });

    const falcon::drives::UpdateReport report = updater.run(index.index_url);
    EXPECT_EQ(falcon::drives::ManifestStatus::kOk, report.status);
    EXPECT_TRUE(report.partial);
    ASSERT_EQ(report.installed_paths.size(), 1u);
    ASSERT_EQ(report.failures.size(), 1u);
    EXPECT_NE(report.failures.front().find("stranger"), std::string::npos);
    EXPECT_NE(report.failures.front().find("permission denied"), std::string::npos);
    EXPECT_TRUE(fs::exists((index.root / "plugins" / "approved.dll").string()));
    EXPECT_FALSE(fs::exists((index.root / "plugins" / "stranger.dll").string()));
}

TEST(MarketPermissions, GrantRecordedByAutoApproveGate) {
    SignedIndex index;
    index.build({{"alpha", {"network"}}});

    const fs::path qdir = index.root / "quarantine";
    falcon::drives::MarketInstaller installer(
        (index.root / "plugins").string(), qdir.string());
    falcon::drives::MarketUpdater updater(installer, index.fetch());

    falcon::drives::MarketPermissionStore store((qdir / "permissions.json").string());
    updater.set_gate([&](const falcon::drives::MarketPluginEntry& entry,
                         const std::string& publisher_id) {
        std::vector<std::string> permissions;
        for (const auto& perm : entry.permissions) {
            permissions.push_back(perm.name);
        }
        store.approve(entry.name, publisher_id, permissions);
        return true;
    });

    const falcon::drives::UpdateReport report = updater.run(index.index_url);
    ASSERT_EQ(falcon::drives::ManifestStatus::kOk, report.status);
    ASSERT_EQ(report.installed_paths.size(), 1u);

    // A subsequent run without the auto-approving gate must pass on the
    // recorded grant.
    falcon::drives::MarketPermissionStore reopened((qdir / "permissions.json").string());
    EXPECT_TRUE(reopened.approved("alpha", "falcon-perm-test", {"network"}));
}

} // namespace
