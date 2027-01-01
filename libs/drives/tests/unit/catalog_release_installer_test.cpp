/**
 * @file catalog_release_installer_test.cpp
 * @brief PLUGCAT-003 signed catalog release updater tests
 */

#include <falcon/drives/catalog_release_installer.hpp>
#include <falcon/drives/remote_catalog_browser.hpp>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/sha.h>

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>
#define FALCON_PLUGCAT_TEST_PID _getpid()
#else
#include <unistd.h>
#define FALCON_PLUGCAT_TEST_PID getpid()
#endif

namespace falcon::drives {
namespace {

namespace fs = std::filesystem;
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
    auto nib = [](char c, unsigned char& v) {
        if (c >= '0' && c <= '9') { v = static_cast<unsigned char>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { v = static_cast<unsigned char>(c - 'a' + 10); return true; }
        return false;
    };
    if (text.size() % 2u != 0u) return false;
    out.clear();
    for (std::size_t i = 0; i < text.size(); i += 2u) {
        unsigned char hi = 0u, lo = 0u;
        if (!nib(text[i], hi) || !nib(text[i + 1], lo)) return false;
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

std::string sha256_hex(const std::string& bytes) {
    unsigned char digest[SHA256_DIGEST_LENGTH] = {};
    SHA256(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), digest);
    return hex_encode(digest, sizeof(digest));
}

std::string read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

struct Key {
    std::string public_hex;
    EVP_PKEY* pkey = nullptr;
    explicit Key(unsigned char seed_byte) {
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
    ~Key() { if (pkey != nullptr) EVP_PKEY_free(pkey); }
    Key(const Key&) = delete;
    Key& operator=(const Key&) = delete;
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

std::string signed_doc(const Json& doc, const Key& key) {
    Json out = doc;
    out["signature"] = key.sign(doc.dump(-1, ' ', false, Json::error_handler_t::strict));
    return out.dump();
}

struct Fixture {
    fs::path root;
    fs::path plugins;
    fs::path quarantine;
    std::map<std::string, std::string> bodies;
    Key root_key{0x11};
    Key catalog_key{0x22};
    std::string now = "2026-12-30T00:00:00Z";
    std::string platform = current_catalog_platform();
    std::string trust_store;
    std::string catalog_url;
    std::string payload_v1 = "falcon-plugin-v1-payload";
    std::string payload_v2 = "falcon-plugin-v2-payload-different-length";

    // CTest runs every gtest_discover_tests entry in a separate process. Include
    // the process id so concurrent fixtures never share and remove the same
    // trust-store directory during a parallel test run.
    Fixture()
        : root(fs::temp_directory_path() /
               ("plugcat003-" +
                std::to_string(static_cast<unsigned long long>(
                    FALCON_PLUGCAT_TEST_PID)) +
                "-" +
                std::to_string(std::chrono::steady_clock::now()
                                   .time_since_epoch()
                                   .count()) +
                "-" + std::to_string(next_id()))),
          plugins(root / "plugins"),
          quarantine(root / "quarantine"),
          trust_store((root / "trust-roots.json").string()),
          catalog_url("https://example.com/catalog.json")
    {
        fs::create_directories(plugins);
        fs::create_directories(quarantine);
        bodies["https://example.com/rel-v1.plugin"] = payload_v1;
        bodies["https://example.com/rel-v2.plugin"] = payload_v2;
        bodies[catalog_url] = catalog_json();
        std::ofstream out(trust_store, std::ios::binary | std::ios::trunc);
        out << R"({"schema_version":1,"roots":[]})";
        out.close();
        RemoteCatalogBrowser browser(trust_store, fetch(), now);
        std::string error;
        const bool added = browser.add_trust_root(trust_root_json(), "official", error);
        EXPECT_TRUE(added) << error;
    }

    ~Fixture() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    static int next_id() {
        static int counter = 0;
        return ++counter;
    }

    std::string trust_root_json() const {
        Json key_entry;
        key_entry["publisher_id"] = "falcon-official";
        key_entry["key_id"] = "ed25519:primary";
        key_entry["public_key"] = catalog_key.public_hex;
        key_entry["catalog_ids"] = Json::array({"official"});
        key_entry["not_before"] = "2025-01-01T00:00:00Z";
        key_entry["not_after"] = "2028-01-01T00:00:00Z";
        key_entry["status"] = "active";
        Json doc;
        doc["schema_version"] = 1;
        doc["root_id"] = "falcon-official-root";
        doc["root_public_key"] = root_key.public_hex;
        doc["keys"] = Json::array({key_entry});
        return signed_doc(doc, root_key);
    }

    Json release(const std::string& id,
                 const std::string& version,
                 const std::string& payload) const {
        Json rel;
        rel["release_id"] = id;
        rel["plugin_type"] = "drive";
        rel["plugin_id"] = "demo-drive";
        rel["version"] = version;
        rel["publisher_id"] = "falcon-official";
        rel["signing_key_id"] = "ed25519:primary";
        rel["abi_version"] = 1;
        rel["falcon_version_range"] = ">=0.9.0,<2.0.0";
        rel["platforms"] = Json::array({platform});
        rel["dependencies"] = Json::array();
        rel["permissions"] = Json::array({"network.http", "storage.read"});
        rel["license"] = "MIT";
        rel["artifact"] = {
            {"url", "https://example.com/" + id + ".plugin"},
            {"length", payload.size()},
            {"sha256", sha256_hex(payload)},
        };
        rel["channel"] = "stable";
        rel["release_notes"] = "Signed " + version;
        return rel;
    }

    std::string catalog_json(const Json& override_releases = Json()) const {
        Json doc;
        doc["schema_version"] = 2;
        doc["catalog_id"] = "official";
        doc["channel"] = "stable";
        doc["updated_at"] = "2026-12-29T12:00:00Z";
        doc["publisher"] = {
            {"id", "falcon-official"},
            {"key_id", "ed25519:primary"},
            {"public_key", catalog_key.public_hex},
        };
        doc["critical_fields"] = Json::array({"schema_version", "catalog_id", "channel",
                                              "publisher", "critical_fields", "revocations",
                                              "releases"});
        doc["revocations"] = Json::array();
        doc["releases"] = override_releases.is_array()
                              ? override_releases
                              : Json::array({release("rel-v1", "1.0.0", payload_v1),
                                             release("rel-v2", "2.0.0", payload_v2)});
        return signed_doc(doc, catalog_key);
    }

    CatalogFetchFn fetch() {
        return [this](const std::string& url, std::string& body, std::string& error) {
            auto it = bodies.find(url);
            if (it == bodies.end()) { error = "not_found"; return false; }
            body = it->second;
            return true;
        };
    }

    CatalogReleaseInstaller installer() {
        const auto fn = fetch();
        RemoteCatalogBrowser browser(trust_store, fn, now);
        std::string error;
        if (!browser.load(error) || browser.trust_roots().empty()) {
            throw std::runtime_error("failed to load test trust store: " + error);
        }
        return CatalogReleaseInstaller(browser, fn, plugins.string(),
                                       quarantine.string(), now, "1.0.0");
    }

    CatalogInstallConfirmation confirmation(const std::string& id = "rel-v1",
                                            const std::string& version = "1.0.0",
                                            const std::string& payload = {}) {
        const std::string body = payload.empty() ? payload_v1 : payload;
        return CatalogInstallConfirmation{
            "confirm-" + id,
            catalog_url, "official", id, "demo-drive", version,
            "https://example.com/" + id + ".plugin",
            sha256_hex(body), body.size(),
            {"network.http", "storage.read"},
        };
    }
};

TEST(CatalogReleaseInstallerTest, ConfirmationSerializationRoundTrip) {
    Fixture f;
    const auto c = f.confirmation();
    std::string error;
    const auto text = serialize_confirmation(c);
    CatalogInstallConfirmation parsed;
    ASSERT_TRUE(parse_confirmation(text, parsed, error)) << error;
    EXPECT_EQ(parsed.confirmation_id, c.confirmation_id);
    EXPECT_EQ(parsed.artifact_sha256, c.artifact_sha256);
    EXPECT_EQ(parsed.artifact_length, c.artifact_length);
    EXPECT_EQ(parsed.permissions, c.permissions);
    EXPECT_FALSE(parse_confirmation(R"({"confirmation_id":"x"})", parsed, error));
    EXPECT_EQ(error, "missing_confirmation_field");
}

TEST(CatalogReleaseInstallerTest, InstallConfirmedReleaseAndReadback) {
    Fixture f;
    auto installer = f.installer();
    std::string error;
    ASSERT_TRUE(installer.confirm(f.confirmation(), error)) << error;
    EXPECT_EQ(installer.confirmations().size(), 1u);

    const auto outcome = installer.install("confirm-rel-v1");
    EXPECT_EQ(outcome.status, CatalogInstallStatus::Ok) << outcome.reason_code;
    EXPECT_EQ(outcome.active_version, "1.0.0");
    EXPECT_TRUE(outcome.restart_required);
    EXPECT_TRUE(fs::exists(outcome.live_path));
    EXPECT_EQ(sha256_hex(read_text(outcome.live_path)), sha256_hex(f.payload_v1));

    std::string version;
    std::string diagnostic;
    EXPECT_TRUE(installer.readback_active_version(
        "demo-drive",
        [](const std::string& v, std::string&) { return v == "1.0.0"; },
        version, diagnostic)) << diagnostic;
    EXPECT_EQ(version, "1.0.0");

    // Update to a second confirmed version; previous active is replaced atomically.
    ASSERT_TRUE(installer.confirm(f.confirmation("rel-v2", "2.0.0", f.payload_v2), error));
    const auto update = installer.install("confirm-rel-v2");
    EXPECT_EQ(update.status, CatalogInstallStatus::Ok) << update.reason_code;
    EXPECT_EQ(update.active_version, "2.0.0");
    EXPECT_EQ(sha256_hex(read_text(update.live_path)), sha256_hex(f.payload_v2));
    EXPECT_TRUE(installer.readback_active_version("demo-drive", {}, version, diagnostic));
    EXPECT_EQ(version, "2.0.0");
}

TEST(CatalogReleaseInstallerTest, MissingConfirmationAndCatalogChangeRequireReconfirm) {
    Fixture f;
    auto installer = f.installer();
    const auto missing = installer.install("confirm-rel-v1");
    EXPECT_EQ(missing.status, CatalogInstallStatus::ConfirmationRequired);
    EXPECT_EQ(missing.reason_code, "confirmation_required");
    EXPECT_FALSE(fs::exists(f.plugins / "demo-drive.plugin"));

    std::string error;
    ASSERT_TRUE(installer.confirm(f.confirmation(), error));
    auto changed = f.confirmation();
    changed.artifact_sha256 = std::string(64u, 'b');
    ASSERT_TRUE(installer.confirm(changed, error));
    const auto rejected = installer.install("confirm-rel-v1");
    EXPECT_EQ(rejected.status, CatalogInstallStatus::ConfirmationChanged);
    EXPECT_EQ(rejected.reason_code, "confirmation_changed");
    EXPECT_FALSE(fs::exists(f.plugins / "demo-drive.plugin"));

    // A re-confirmation with the original digest succeeds.
    ASSERT_TRUE(installer.confirm(f.confirmation(), error));
    f.bodies[f.catalog_url] = f.catalog_json();
    auto tampered = f.bodies[f.catalog_url];
    const auto at = tampered.find("Signed 1.0.0");
    ASSERT_NE(at, std::string::npos);
    tampered.replace(at, std::string("Signed 1.0.0").size(), "Signed 1.0.X");
    f.bodies[f.catalog_url] = tampered;
    const auto catalog_rejected = installer.install("confirm-rel-v1");
    EXPECT_EQ(catalog_rejected.status, CatalogInstallStatus::CatalogRejected);
    EXPECT_EQ(catalog_rejected.reason_code, "bad_catalog_signature");
    EXPECT_FALSE(fs::exists(f.plugins / "demo-drive.plugin"));
}

TEST(CatalogReleaseInstallerTest, DigestAndLengthMismatchPreserveActiveVersion) {
    Fixture f;
    auto installer = f.installer();
    std::string error;
    ASSERT_TRUE(installer.confirm(f.confirmation(), error));
    ASSERT_EQ(installer.install("confirm-rel-v1").status, CatalogInstallStatus::Ok);

    // Serve corrupted bytes for the same URL: signed length differs.
    auto tampered_fetch = [&f](const std::string& url,
                               std::string& body,
                               std::string& err) {
        if (url == "https://example.com/rel-v2.plugin") {
            body = "corrupted-v2-payload";
            return true;
        }
        return f.fetch()(url, body, err);
    };
    const auto fn = f.fetch();
    RemoteCatalogBrowser browser(f.trust_store, fn, f.now);
    browser.load(error);
    CatalogReleaseInstaller bad_installer(browser, tampered_fetch,
                                          f.plugins.string(), f.quarantine.string(),
                                          f.now, "1.0.0");
    ASSERT_TRUE(bad_installer.confirm(f.confirmation("rel-v2", "2.0.0", f.payload_v2),
                                      error));
    const auto mismatch = bad_installer.install("confirm-rel-v2");
    EXPECT_EQ(mismatch.status, CatalogInstallStatus::LengthMismatch);
    EXPECT_EQ(mismatch.reason_code, "artifact_length_mismatch");
    EXPECT_EQ(sha256_hex(read_text(f.plugins / "demo-drive.plugin")),
              sha256_hex(f.payload_v1));
    std::string version;
    std::string diagnostic;
    EXPECT_TRUE(bad_installer.readback_active_version("demo-drive", {}, version, diagnostic));
    EXPECT_EQ(version, "1.0.0");
    EXPECT_TRUE(fs::exists(bad_installer.diagnostic_path()));

    // Same length but flipped byte -> SHA-256 mismatch.
    std::string flipped = f.payload_v2;
    flipped[5] = (flipped[5] == 'A') ? 'B' : 'A';
    auto flipped_fetch = [&f, flipped](const std::string& url,
                                       std::string& body,
                                       std::string& err) {
        if (url == "https://example.com/rel-v2.plugin") { body = flipped; return true; }
        return f.fetch()(url, body, err);
    };
    CatalogReleaseInstaller flipped_installer(browser, flipped_fetch,
                                              f.plugins.string(), f.quarantine.string(),
                                              f.now, "1.0.0");
    ASSERT_TRUE(flipped_installer.confirm(f.confirmation("rel-v2", "2.0.0", f.payload_v2),
                                          error));
    const auto digest = flipped_installer.install("confirm-rel-v2");
    EXPECT_EQ(digest.status, CatalogInstallStatus::DigestMismatch);
    EXPECT_EQ(digest.reason_code, "artifact_sha256_mismatch");
    EXPECT_EQ(sha256_hex(read_text(f.plugins / "demo-drive.plugin")),
              sha256_hex(f.payload_v1));
}

TEST(CatalogReleaseInstallerTest, PromoteFailureRollsBackAndReadbackDetectsTampering) {
    Fixture f;
    auto installer = f.installer();
    std::string error;
    ASSERT_TRUE(installer.confirm(f.confirmation(), error));
    ASSERT_EQ(installer.install("confirm-rel-v1").status, CatalogInstallStatus::Ok);
    const std::string v1_sha = sha256_hex(f.payload_v1);

    // Block the active-version record write after the payload was promoted;
    // the installer must restore the previous active payload and version.
    const fs::path active = f.plugins / "demo-drive.active.json";
    fs::create_directory(active.string() + ".tmp");
    ASSERT_TRUE(installer.confirm(f.confirmation("rel-v2", "2.0.0", f.payload_v2), error));
    const auto failed = installer.install("confirm-rel-v2");
    EXPECT_EQ(failed.status, CatalogInstallStatus::StageFailed);
    EXPECT_EQ(failed.reason_code, "active_record_write_failed");
    fs::remove(active.string() + ".tmp");
    EXPECT_EQ(sha256_hex(read_text(f.plugins / "demo-drive.plugin")), v1_sha);
    EXPECT_FALSE(fs::exists(f.quarantine / "demo-drive.previous.plugin"));

    std::string version;
    std::string diagnostic;
    EXPECT_TRUE(installer.readback_active_version("demo-drive", {}, version, diagnostic));
    EXPECT_EQ(version, "1.0.0");

    std::ofstream tamper(f.plugins / "demo-drive.plugin", std::ios::binary | std::ios::trunc);
    tamper << "tampered-after-install";
    tamper.close();
    EXPECT_FALSE(installer.readback_active_version("demo-drive", {}, version, diagnostic));
    EXPECT_EQ(diagnostic, "active_payload_digest_mismatch");
}

TEST(CatalogReleaseInstallerTest, ConfirmRequiresLoadedTrustRoot) {
    Fixture f;
    const auto fn = f.fetch();
    {
        std::ofstream empty(f.trust_store, std::ios::binary | std::ios::trunc);
        empty << R"({"schema_version":1,"roots":[]})";
    }
    RemoteCatalogBrowser empty_browser(f.trust_store, fn, f.now);
    std::string error;
    ASSERT_TRUE(empty_browser.load(error)) << error;
    ASSERT_TRUE(empty_browser.trust_roots().empty());
    CatalogReleaseInstaller installer(empty_browser, fn, f.plugins.string(),
                                      f.quarantine.string(), f.now, "1.0.0");
    EXPECT_FALSE(installer.confirm(f.confirmation(), error));
    EXPECT_EQ(error, "no_trust_root");

    {
        std::ofstream broken(f.trust_store, std::ios::binary | std::ios::trunc);
        broken << "{not json";
    }
    RemoteCatalogBrowser broken_browser(f.trust_store, fn, f.now);
    EXPECT_FALSE(broken_browser.load(error));
    EXPECT_EQ(error, "invalid_trust_store");
}

} // namespace
} // namespace falcon::drives
