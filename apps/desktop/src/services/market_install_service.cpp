/**
 * @file market_install_service.cpp
 * @brief MarketInstallService: local index file + injected gate.
 */

#include "market_install_service.hpp"

#include <fstream>
#include <sstream>
#include <utility>

namespace falcon::desktop {
namespace {

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

const char* status_name(falcon::drives::ManifestStatus status) {
    using falcon::drives::ManifestStatus;
    switch (status) {
        case ManifestStatus::kOk:                  return "ok";
        case ManifestStatus::kBadJson:             return "bad-json";
        case ManifestStatus::kBadVersion:          return "bad-version";
        case ManifestStatus::kBadSignature:        return "bad-signature";
        case ManifestStatus::kNoPublisherKey:      return "no-publisher-key";
        case ManifestStatus::kAbiosMismatch:       return "abi-mismatch";
        case ManifestStatus::kPlatformUnsupported: return "platform-unsupported";
        case ManifestStatus::kLicenseMissing:      return "license-missing";
        case ManifestStatus::kPermissionUnknown:   return "permission-unknown";
        case ManifestStatus::kShaMismatch:         return "sha-mismatch";
        case ManifestStatus::kDownloadFailed:      return "download-failed";
    }
    return "unknown";
}

} // namespace

MarketInstallService::MarketInstallService(std::string plugins_dir,
                                           std::string quarantine_dir)
    : plugins_dir_(std::move(plugins_dir)),
      quarantine_dir_(std::move(quarantine_dir)) {}

std::string MarketInstallService::permission_store_path() const {
    return quarantine_dir_ + "/permissions.json";
}

MarketInstallOutcome MarketInstallService::install_from_index(
    const std::string& index_path, Gate gate) {
    falcon::drives::MarketInstaller installer(plugins_dir_, quarantine_dir_);
    falcon::drives::MarketUpdater updater(
        installer, [](const std::string& path) { return read_file(path); });
    if (gate) updater.set_gate(std::move(gate));

    const falcon::drives::UpdateReport report = updater.run(index_path);

    MarketInstallOutcome outcome;
    outcome.index_verified = report.status == falcon::drives::ManifestStatus::kOk;
    outcome.status = status_name(report.status);
    outcome.installed_paths = std::move(report.installed_paths);
    outcome.failures = std::move(report.failures);
    return outcome;
}

} // namespace falcon::desktop
