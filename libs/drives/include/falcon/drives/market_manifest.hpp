/**
 * @file market_manifest.hpp
 * @brief Signed plugin-market manifest verification (PLUGIN-MARKET-001, slice 1)
 *
 * First deliverable of the signed marketplace: a manifest of installable
 * plugins verified end-to-end before any library is loaded. The verifier
 * enforces Ed25519 publisher signatures over the canonical manifest bytes,
 * SHA-256 payload integrity, and ABI / platform / version / license /
 * permission gates. The installer stages payloads into a quarantine
 * directory and only atomically promotes a payload to the live plugin dir
 * after every gate passes; nothing is loaded from the quarantine directly.
 * A rollback record lets a failed or later-revoked install return to the
 * previous state without touching unrelated plugins.
 */

#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace falcon::drives {

inline constexpr std::uint32_t kMarketManifestVersion = 1;

struct MarketPermission {
    std::string name;
};

struct MarketPluginEntry {
    std::string name;
    std::string version;
    std::string abi_version;          // e.g. "1" — must match the loader's ABI
    std::vector<std::string> platforms;  // e.g. {"windows","linux","macos"}
    std::string license;              // SPDX id
    std::vector<MarketPermission> permissions;
    std::string url;
    std::string sha256;
    std::string payload_path;         // local staged path or url
};

struct MarketManifest {
    std::uint32_t version = 0;
    std::string publisher_id;
    std::string publisher_public_key; // hex Ed25519 public key
    std::string signature;            // hex Ed25519 signature over canonical bytes
    std::vector<MarketPluginEntry> plugins;
};

enum class ManifestStatus {
    kOk = 0,
    kBadJson,
    kBadVersion,
    kBadSignature,
    kNoPublisherKey,
    kAbiosMismatch,
    kPlatformUnsupported,
    kLicenseMissing,
    kPermissionUnknown,
    kShaMismatch,
    kDownloadFailed,
};

/// Parse a manifest JSON and verify the Ed25519 signature over the canonical
/// manifest bytes (all fields except `signature`, sorted key order).
ManifestStatus verify_manifest(const std::string& json_text, MarketManifest& out);

/// Canonical manifest bytes (sorted keys, no `signature` field) used for signing.
std::string canonical_manifest_bytes(const MarketManifest& manifest);

/// Current loader ABI version the manifest must match.
std::string current_abi_version();

/// Current platform id ("windows" / "linux" / "macos").
std::string current_platform();

/// SHA-256 of a file, lowercase hex, or empty on failure.
std::string sha256_file(const std::string& path);

/// Install a verified plugin payload: quarantine -> integrity -> ABI/platform
/// gates -> atomic promote. Returns the live plugin path on success.
struct InstallResult {
    ManifestStatus status = ManifestStatus::kOk;
    std::string installed_path;
    std::string message;
};

class MarketInstaller {
public:
    explicit MarketInstaller(std::string plugin_dir, std::string quarantine_dir);
    MarketInstaller(const MarketInstaller&) = delete;
    MarketInstaller& operator=(const MarketInstaller&) = delete;

    /// Stage (copy) payload from entry.payload_path into the quarantine, verify
    /// SHA-256 and gates, then atomically promote. On failure the quarantine is
    /// cleaned and nothing changes in the live dir.
    InstallResult install(const MarketPluginEntry& entry);

    /// Roll back a previous install (delete the live file; record stays for audit).
    bool rollback(const std::string& installed_path);

    /// Path of the rollback/audit record (JSONL of install/rollback events).
    std::string record_path() const;

private:
    std::string plugin_dir_;
    std::string quarantine_dir_;
    std::string record_path_;
};

} // namespace falcon::drives
