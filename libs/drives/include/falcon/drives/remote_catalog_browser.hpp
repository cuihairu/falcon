/**
 * @file remote_catalog_browser.hpp
 * @brief PLUGCAT-002/003 Qt-free remote catalog trust-root manager and browser
 *
 * Manages official/custom catalog trust roots and verifies remote signed
 * catalogs against them before any release is shown as installable. Trust
 * roots and catalogs follow the PLUGCAT-001 schema v2 and PLUGCAT-004
 * trust-root schema v1 contracts verified by scripts/falcon_plugin_catalog.py
 * and scripts/falcon_catalog_trust.py.
 *
 * The service is Qt-free; the desktop page injects a network getter and
 * renders the returned views. Signature failure, expiry, clock anomaly and
 * unauthorized publisher/key never yield installable releases.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace falcon::drives {

struct CatalogTrustRoot {
    std::string root_id;
    std::string root_public_key;
    std::string source = "custom";  // "official" | "custom"
    std::string added_at;
    std::string root_json;  // signature-verified trust root document
};

struct CatalogReleaseView {
    std::string catalog_id;
    std::string release_id;
    std::string plugin_id;
    std::string plugin_type;
    std::string version;
    std::string publisher_id;
    std::string signing_key_id;
    std::uint32_t abi_version = 0u;
    std::string falcon_version_range;
    std::vector<std::string> platforms;
    std::vector<std::string> dependencies;
    std::vector<std::string> permissions;
    std::string license;
    std::string artifact_url;
    std::string artifact_sha256;
    std::uint64_t artifact_length = 0u;
    std::string channel;
    std::string release_notes;
    bool compatible = false;
    std::string compatibility_reason;
    bool restart_required = false;
};

struct CatalogBrowseResult {
    enum class Status {
        Ok,
        FetchFailed,
        InvalidDocument,
        InvalidSignature,
        Expired,
        ClockAnomaly,
        UntrustedPublisher,
        RevokedKey,
    };

    Status status = Status::InvalidDocument;
    std::string reason_code;
    std::string message;
    std::string catalog_id;
    std::string publisher_id;
    std::vector<CatalogReleaseView> releases;

    [[nodiscard]] bool install_allowed() const noexcept {
        return status == Status::Ok;
    }
    [[nodiscard]] bool has_compatible_release() const noexcept {
        for (const auto& r : releases) {
            if (r.compatible) return true;
        }
        return false;
    }
};

std::string catalog_browse_status_name(CatalogBrowseResult::Status status);

/// Catalog platform token for the current build ("windows-x86_64", ...).
std::string current_catalog_platform();

/// Verify and canonicalize Ed25519 raw public key (64 hex) / signature (128 hex).
bool catalog_verify_ed25519(const std::string& canonical_payload,
                            const std::string& public_key_hex,
                            const std::string& signature_hex);

/// Return canonical UTF-8 compact JSON (sorted keys, integer-only numbers),
/// or false if the document contains non-canonical numbers.
bool catalog_canonical_json(const std::string& json_text,
                            std::string& canonical_out,
                            std::string& error);

class RemoteCatalogBrowser {
public:
    /// Returns false on IO error; sets body on success or error text on failure.
    using FetchFn = std::function<bool(const std::string& url,
                                       std::string& body,
                                       std::string& error)>;

    RemoteCatalogBrowser(std::string trust_store_path,
                         FetchFn fetch,
                         std::string now_iso = {});

    /// Load persisted trust roots; invalid store is rejected rather than trusted.
    bool load(std::string& error);
    [[nodiscard]] const std::vector<CatalogTrustRoot>& trust_roots() const noexcept {
        return roots_;
    }
    [[nodiscard]] const std::string& trust_store_path() const noexcept {
        return trust_store_path_;
    }

    /// Parse, signature-verify and persist a new trust root document.
    bool add_trust_root(const std::string& root_json,
                        const std::string& source,
                        std::string& error);
    bool remove_trust_root(const std::string& root_id, std::string& error);

    /// Fetch one catalog URL and verify it against every loaded trust root.
    /// On any rejection, releases is empty and install_allowed() is false.
    CatalogBrowseResult browse(const std::string& catalog_url,
                               const std::string& platform,
                               const std::string& falcon_version,
                               std::uint32_t abi_version);

private:
    std::string trust_store_path_;
    FetchFn fetch_;
    std::string now_iso_;
    std::vector<CatalogTrustRoot> roots_;

    bool save(std::string& error) const;
};

} // namespace falcon::drives
