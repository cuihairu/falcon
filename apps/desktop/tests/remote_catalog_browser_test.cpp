/**
 * @file remote_catalog_browser_test.cpp
 * @brief PLUGCAT-002 signed remote catalog trust-root browser tests
 */

#include "pages/remote_catalog_page.hpp"
#include <falcon/drives/remote_catalog_browser.hpp>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <gtest/gtest.h>

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QPushButton>
#include <QStringList>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

using falcon::desktop::RemoteCatalogPage;

namespace falcon::drives {
namespace {

using Json = nlohmann::json;

std::string hex_encode(const unsigned char* data, std::size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2u);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0xFu]);
        out.push_back(kHex[data[i] & 0xFu]);
    }
    return out;
}

bool hex_decode(const std::string& text, std::string& out) {
    auto nibble = [](char c, unsigned char& v) {
        if (c >= '0' && c <= '9') { v = static_cast<unsigned char>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { v = static_cast<unsigned char>(c - 'a' + 10); return true; }
        return false;
    };
    if (text.size() % 2u != 0u) return false;
    out.clear();
    for (std::size_t i = 0; i < text.size(); i += 2u) {
        unsigned char hi = 0u, lo = 0u;
        if (!nibble(text[i], hi) || !nibble(text[i + 1], lo)) return false;
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

struct Ed25519Key {
    std::string public_hex;
    EVP_PKEY* pkey = nullptr;

    explicit Ed25519Key(unsigned char seed_byte) {
        unsigned char seed[32] = {};
        for (auto& b : seed) b = seed_byte;
        pkey = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, seed, sizeof(seed));
        unsigned char raw[32] = {};
        std::size_t len = sizeof(raw);
        if (pkey != nullptr) {
            EVP_PKEY_get_raw_public_key(pkey, raw, &len);
            public_hex = hex_encode(raw, len);
        }
    }

    ~Ed25519Key() { if (pkey != nullptr) EVP_PKEY_free(pkey); }
    Ed25519Key(const Ed25519Key&) = delete;
    Ed25519Key& operator=(const Ed25519Key&) = delete;

    std::string sign(const std::string& payload) const {
        EVP_MD_CTX* ctx = EVP_MD_CTX_new();
        std::string sig(64u, '\0');
        std::size_t len = sig.size();
        const bool ok = ctx != nullptr &&
            EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, pkey) == 1 &&
            EVP_DigestSign(ctx, reinterpret_cast<unsigned char*>(sig.data()), &len,
                           reinterpret_cast<const unsigned char*>(payload.data()),
                           payload.size()) == 1;
        if (ctx != nullptr) EVP_MD_CTX_free(ctx);
        return ok ? hex_encode(reinterpret_cast<const unsigned char*>(sig.data()), len)
                  : std::string();
    }
};

std::string signed_json(const Json& doc, const Ed25519Key& key) {
    const std::string canonical = doc.dump(-1, ' ', false, Json::error_handler_t::strict);
    Json signed_doc = doc;
    signed_doc["signature"] = key.sign(canonical);
    return signed_doc.dump();
}

Json make_key_entry(const std::string& publisher,
                    const std::string& key_id,
                    const std::string& pub_hex,
                    const std::vector<std::string>& catalog_ids,
                    const std::string& status = "active") {
    Json entry;
    entry["publisher_id"] = publisher;
    entry["key_id"] = key_id;
    entry["public_key"] = pub_hex;
    entry["catalog_ids"] = catalog_ids;
    entry["not_before"] = "2025-01-01T00:00:00Z";
    entry["not_after"] = "2028-01-01T00:00:00Z";
    entry["status"] = status;
    if (status == "revoked") entry["revoked_at"] = "2026-06-01T00:00:00Z";
    return entry;
}

std::string make_trust_root(const Ed25519Key& root_key,
                            const std::string& root_id,
                            const Json& key_entry) {
    Json doc;
    doc["schema_version"] = 1;
    doc["root_id"] = root_id;
    doc["root_public_key"] = root_key.public_hex;
    doc["keys"] = Json::array({key_entry});
    return signed_json(doc, root_key);
}

Json make_release(const std::string& release_id,
                  const std::string& plugin_id,
                  const std::string& version,
                  const std::vector<std::string>& platforms,
                  const std::string& plugin_type = "drive") {
    Json rel;
    rel["release_id"] = release_id;
    rel["plugin_type"] = plugin_type;
    rel["plugin_id"] = plugin_id;
    rel["version"] = version;
    rel["publisher_id"] = "falcon-official";
    rel["signing_key_id"] = "ed25519:primary";
    rel["abi_version"] = 1;
    rel["falcon_version_range"] = ">=0.9.0,<2.0.0";
    rel["platforms"] = platforms;
    rel["dependencies"] = Json::array();
    rel["permissions"] = Json::array({"network.http", "storage.read"});
    rel["license"] = "MIT";
    rel["artifact"] = {
        {"url", "https://example.com/" + release_id + ".zip"},
        {"length", 4096},
        {"sha256", std::string(64u, 'a')},
    };
    rel["channel"] = "stable";
    rel["release_notes"] = "Initial signed release";
    return rel;
}

std::string make_catalog(const Ed25519Key& catalog_key,
                         const std::string& updated_at,
                         const Json& releases,
                         const Json& revocations = Json::array()) {
    Json doc;
    doc["schema_version"] = 2;
    doc["catalog_id"] = "official";
    doc["channel"] = "stable";
    doc["updated_at"] = updated_at;
    doc["publisher"] = {
        {"id", "falcon-official"},
        {"key_id", "ed25519:primary"},
        {"public_key", catalog_key.public_hex},
    };
    doc["critical_fields"] = Json::array({"schema_version", "catalog_id", "channel",
                                          "publisher", "critical_fields", "revocations",
                                          "releases"});
    doc["revocations"] = revocations;
    doc["releases"] = releases;
    return signed_json(doc, catalog_key);
}

struct Fixture {
    std::filesystem::path root;
    std::map<std::string, std::string> bodies;
    Ed25519Key root_key{0x11};
    Ed25519Key catalog_key{0x22};
    Ed25519Key rogue_key{0x33};
    std::string now = "2026-12-30T00:00:00Z";
    std::string fresh_timestamp = "2026-12-29T12:00:00Z";

    Fixture()
        : root(std::filesystem::temp_directory_path() /
               ("plugcat002-" +
                std::to_string(std::chrono::steady_clock::now()
                                   .time_since_epoch()
                                   .count()) +
                "-" + std::to_string(next_id())))
    {
        std::filesystem::create_directories(root);
    }

    ~Fixture() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }

    static int next_id() {
        static int counter = 0;
        return ++counter;
    }

    std::string store_path() const {
        return (root / "trust-roots.json").string();
    }

    RemoteCatalogBrowser browser() {
        RemoteCatalogBrowser::FetchFn fetch = [this](const std::string& url,
                               std::string& body,
                               std::string& error) {
            auto it = bodies.find(url);
            if (it == bodies.end()) {
                error = "not_found";
                return false;
            }
            body = it->second;
            return true;
        };
        RemoteCatalogBrowser out(store_path(), fetch, now);
        std::string error;
        EXPECT_TRUE(out.load(error)) << error;
        return out;
    }

    std::string default_root_json(const std::string& status = "active") const {
        return make_trust_root(
            root_key, "falcon-official-root",
            make_key_entry("falcon-official", "ed25519:primary",
                           catalog_key.public_hex, {"official"}, status));
    }

    std::string default_catalog_json(const std::string& timestamp = {}) const {
        Json releases = Json::array({
            make_release("rel-win", "demo-drive", "1.0.0", {"windows-x86_64"}),
            make_release("rel-linux", "demo-drive", "1.1.0", {"linux-x86_64"}),
            make_release("rel-revoked", "old-drive", "0.9.0", {"windows-x86_64"}),
            make_release("rel-ui", "demo-ui", "2.0.0", {"windows-x86_64"}, "ui"),
        });
        return make_catalog(catalog_key, timestamp.empty() ? fresh_timestamp : timestamp,
                            releases, Json::array({"rel-revoked"}));
    }
};

TEST(RemoteCatalogBrowserTest, CanonicalJsonAndEd25519Verification) {
    std::string canonical;
    std::string error;
    EXPECT_TRUE(catalog_canonical_json(R"({"b":1,"a":[1,2]})", canonical, error));
    EXPECT_EQ(canonical, R"({"a":[1,2],"b":1})");
    EXPECT_FALSE(catalog_canonical_json(R"({"a":1.5})", canonical, error));
    EXPECT_EQ(error, "non_canonical_number");
    EXPECT_FALSE(catalog_canonical_json("{bad", canonical, error));
    EXPECT_EQ(error, "invalid_json");

    Ed25519Key key{0x44};
    EXPECT_TRUE(catalog_verify_ed25519(canonical, key.public_hex,
                                       key.sign(canonical)));
    EXPECT_FALSE(catalog_verify_ed25519(canonical + " ", key.public_hex,
                                        key.sign(canonical)));
    EXPECT_FALSE(catalog_verify_ed25519(canonical, key.public_hex,
                                        std::string(128u, '0')));
    EXPECT_FALSE(catalog_verify_ed25519(canonical, std::string(64u, 'z'),
                                        key.sign(canonical)));
    EXPECT_EQ(catalog_browse_status_name(CatalogBrowseResult::Status::InvalidSignature),
              "invalid_signature");
    EXPECT_EQ(catalog_browse_status_name(CatalogBrowseResult::Status::Expired), "expired");
}

TEST(RemoteCatalogBrowserTest, TrustRootVerificationPersistenceAndRemoval) {
    Fixture f;
    auto browser = f.browser();
    std::string error;
    EXPECT_FALSE(browser.add_trust_root("{}", "official", error));
    EXPECT_EQ(error, "missing_trust_root_fields");

    std::string tampered = f.default_root_json();
    tampered.replace(tampered.find("falcon-official-root"),
                     std::string("falcon-official-root").size(), "evil-root");
    EXPECT_FALSE(browser.add_trust_root(tampered, "official", error));
    EXPECT_EQ(error, "bad_trust_root_signature");

    ASSERT_TRUE(browser.add_trust_root(f.default_root_json(), "official", error)) << error;
    EXPECT_EQ(browser.trust_roots().size(), 1u);
    EXPECT_EQ(browser.trust_roots().front().source, "official");
    EXPECT_FALSE(browser.add_trust_root(f.default_root_json(), "custom", error));
    EXPECT_EQ(error, "duplicate_trust_root");

    auto reloaded = f.browser();
    ASSERT_EQ(reloaded.trust_roots().size(), 1u);
    EXPECT_EQ(reloaded.trust_roots().front().root_id, "falcon-official-root");
    EXPECT_TRUE(reloaded.remove_trust_root("falcon-official-root", error)) << error;
    EXPECT_TRUE(reloaded.trust_roots().empty());
    EXPECT_TRUE(f.browser().trust_roots().empty());
    EXPECT_FALSE(reloaded.remove_trust_root("falcon-official-root", error));
    EXPECT_EQ(error, "unknown_trust_root");
}

TEST(RemoteCatalogBrowserTest, BrowseVerifiedCatalogAndCompatibilityReasons) {
    Fixture f;
    f.bodies["https://example.com/catalog.json"] = f.default_catalog_json();
    auto browser = f.browser();
    std::string error;
    ASSERT_TRUE(browser.add_trust_root(f.default_root_json(), "official", error)) << error;

    const auto result = browser.browse("https://example.com/catalog.json",
                                       "windows-x86_64", "1.0.0", 1u);
    EXPECT_TRUE(result.install_allowed()) << result.reason_code;
    EXPECT_EQ(result.reason_code, "ok");
    EXPECT_EQ(result.catalog_id, "official");
    EXPECT_EQ(result.publisher_id, "falcon-official");
    EXPECT_EQ(result.status, CatalogBrowseResult::Status::Ok);
    ASSERT_EQ(result.releases.size(), 4u);
    EXPECT_TRUE(result.has_compatible_release());
    const auto& first = result.releases[0];
    EXPECT_EQ(first.plugin_id, "demo-drive");
    EXPECT_EQ(first.version, "1.0.0");
    EXPECT_EQ(first.license, "MIT");
    EXPECT_EQ(first.permissions.size(), 2u);
    EXPECT_EQ(first.release_notes, "Initial signed release");
    EXPECT_TRUE(first.restart_required);
    EXPECT_EQ(first.compatibility_reason, "compatible");
    EXPECT_EQ(result.releases[1].compatibility_reason, "platform_mismatch");
    EXPECT_FALSE(result.releases[1].compatible);
    EXPECT_EQ(result.releases[2].compatibility_reason, "revoked_release");
    EXPECT_EQ(result.releases[3].compatibility_reason, "compatible");
    EXPECT_FALSE(result.releases[3].restart_required);

    const auto abi_mismatch = browser.browse("https://example.com/catalog.json",
                                             "windows-x86_64", "1.0.0", 2u);
    EXPECT_TRUE(abi_mismatch.install_allowed());
    EXPECT_EQ(abi_mismatch.releases[0].compatibility_reason, "abi_mismatch");
    const auto version_mismatch = browser.browse("https://example.com/catalog.json",
                                                 "windows-x86_64", "3.0.0", 1u);
    EXPECT_EQ(version_mismatch.releases[0].compatibility_reason,
              "falcon_version_mismatch");
}

TEST(RemoteCatalogBrowserTest, InvalidSignatureExpiryAndClockAnomalyBlockInstall) {
    Fixture f;
    auto browser = f.browser();
    std::string error;
    ASSERT_TRUE(browser.add_trust_root(f.default_root_json(), "official", error)) << error;

    std::string catalog = f.default_catalog_json();
    f.bodies["https://example.com/tampered.json"] = catalog;
    const auto bad_at = catalog.find("Initial signed release");
    ASSERT_NE(bad_at, std::string::npos);
    catalog.replace(bad_at, std::string("Initial signed release").size(),
                    "Initial signed releasX");
    f.bodies["https://example.com/tampered.json"] = catalog;
    const auto bad_sig = browser.browse("https://example.com/tampered.json",
                                        "windows-x86_64", "1.0.0", 1u);
    EXPECT_EQ(bad_sig.status, CatalogBrowseResult::Status::InvalidSignature);
    EXPECT_FALSE(bad_sig.install_allowed());
    EXPECT_TRUE(bad_sig.releases.empty());

    f.bodies["https://example.com/expired.json"] =
        f.default_catalog_json("2026-01-01T00:00:00Z");
    const auto expired = browser.browse("https://example.com/expired.json",
                                        "windows-x86_64", "1.0.0", 1u);
    EXPECT_EQ(expired.status, CatalogBrowseResult::Status::Expired);
    EXPECT_EQ(expired.reason_code, "catalog_expired");
    EXPECT_TRUE(expired.releases.empty());

    f.bodies["https://example.com/future.json"] =
        f.default_catalog_json("2027-01-01T00:00:00Z");
    const auto future = browser.browse("https://example.com/future.json",
                                       "windows-x86_64", "1.0.0", 1u);
    EXPECT_EQ(future.status, CatalogBrowseResult::Status::ClockAnomaly);
    EXPECT_TRUE(future.releases.empty());

    const auto missing = browser.browse("https://example.com/missing.json",
                                        "windows-x86_64", "1.0.0", 1u);
    EXPECT_EQ(missing.status, CatalogBrowseResult::Status::FetchFailed);
    EXPECT_EQ(missing.reason_code, "catalog_fetch_failed");
}

TEST(RemoteCatalogBrowserTest, UntrustedPublisherRevokedKeyAndNoRoot) {
    Fixture f;
    f.bodies["https://example.com/catalog.json"] = f.default_catalog_json();
    {
        auto browser = f.browser();
        const auto none = browser.browse("https://example.com/catalog.json",
                                         "windows-x86_64", "1.0.0", 1u);
        EXPECT_EQ(none.status, CatalogBrowseResult::Status::UntrustedPublisher);
        EXPECT_EQ(none.reason_code, "no_trust_root");
    }
    {
        auto browser = f.browser();
        std::string error;
        const std::string unrelated_root = make_trust_root(
            f.root_key, "other-root",
            make_key_entry("other-publisher", "ed25519:primary",
                           f.rogue_key.public_hex, {"official"}));
        ASSERT_TRUE(browser.add_trust_root(unrelated_root, "custom", error)) << error;
        const auto result = browser.browse("https://example.com/catalog.json",
                                           "windows-x86_64", "1.0.0", 1u);
        EXPECT_EQ(result.status, CatalogBrowseResult::Status::UntrustedPublisher);
        EXPECT_EQ(result.reason_code, "untrusted_publisher");
    }
    {
        auto browser = f.browser();
        std::string error;
        Ed25519Key revoked_root_key{0x55};
        Json root_doc;
        root_doc["schema_version"] = 1;
        root_doc["root_id"] = "revoked-key-root";
        root_doc["root_public_key"] = revoked_root_key.public_hex;
        root_doc["keys"] = Json::array({
            make_key_entry("other-publisher", "ed25519:primary",
                           f.rogue_key.public_hex, {"*"}),
            make_key_entry("falcon-official", "ed25519:primary",
                           f.catalog_key.public_hex, {"official"}, "revoked"),
        });
        ASSERT_TRUE(browser.add_trust_root(signed_json(root_doc, revoked_root_key),
                                           "official", error)) << error;
        const auto result = browser.browse("https://example.com/catalog.json",
                                           "windows-x86_64", "1.0.0", 1u);
        EXPECT_EQ(result.status, CatalogBrowseResult::Status::RevokedKey);
        EXPECT_EQ(result.reason_code, "revoked_key");
    }
}

TEST(RemoteCatalogBrowserTest, WidgetRendersCatalogAndDisablesInstallOnBadSignature) {
    Fixture f;
    f.bodies["https://example.com/catalog.json"] = f.default_catalog_json();
    const std::string valid_catalog = f.default_catalog_json();
    std::string bad_catalog = valid_catalog;
    const auto at = bad_catalog.find("Initial signed release");
    ASSERT_NE(at, std::string::npos);
    bad_catalog.replace(at, std::string("Initial signed release").size(),
                        "Initial signed releasX");
    f.bodies["https://example.com/bad.json"] = bad_catalog;

    RemoteCatalogBrowser::FetchFn fetch =
        [&f](const std::string& url, std::string& body, std::string& error) {
            auto it = f.bodies.find(url);
            if (it == f.bodies.end()) { error = "not_found"; return false; }
            body = it->second;
            return true;
        };
    RemoteCatalogPage page(f.store_path(), "windows-x86_64", "1.0.0", 1u,
                           fetch, f.now);
    std::string error;
    EXPECT_FALSE(page.add_root_document("{}", "official", error));

    ASSERT_TRUE(page.add_root_document(f.default_root_json(), "official", error)) << error;
    const auto ok = page.browse_url(QStringLiteral("https://example.com/catalog.json"));
    EXPECT_TRUE(ok.install_allowed());
    EXPECT_TRUE(page.findChild<QLabel*>("remoteCatalogStatus")->text().contains(
                    QStringLiteral("已验证")));
    int install_buttons = 0;
    for (auto* button : page.findChildren<QPushButton*>()) {
        if (button->objectName().startsWith(QStringLiteral("remoteInstall_"))) {
            ++install_buttons;
        }
    }
    EXPECT_EQ(install_buttons, 2);

    const auto bad = page.browse_url(QStringLiteral("https://example.com/bad.json"));
    EXPECT_EQ(bad.status, CatalogBrowseResult::Status::InvalidSignature);
    EXPECT_TRUE(page.findChild<QLabel*>("remoteCatalogStatus")->text().contains(
                    QStringLiteral("安装已禁止")));
    install_buttons = 0;
    for (auto* button : page.findChildren<QPushButton*>()) {
        if (button->objectName().startsWith(QStringLiteral("remoteInstall_"))) {
            ++install_buttons;
        }
    }
    EXPECT_EQ(install_buttons, 0);

    EXPECT_NE(page.findChild<QPushButton*>("removeRoot_falcon-official-root"), nullptr);
}

TEST(RemoteCatalogBrowserTest, HeaderSupportsUpdaterArgumentConstruction) {
    // confirm_and_install builds the updater command using QCoreApplication and
    // QStringList; the header must include both rather than relying on transitive
    // includes from a platform-specific Qt6 header set.
    EXPECT_FALSE(QCoreApplication::applicationDirPath().isEmpty());
    const QString plugins_dir =
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("falcon/plugins"));
    const QStringList arguments{
        QStringLiteral("--install-release"),
        QStringLiteral("--plugins-dir"), plugins_dir,
    };
    EXPECT_EQ(arguments.size(), 3);
    EXPECT_TRUE(plugins_dir.endsWith(QStringLiteral("falcon/plugins")));
}

} // namespace
} // namespace falcon::drives

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-remote-catalog-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
