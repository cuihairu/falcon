/**
 * @file market_updater.cpp
 * @brief Implementation of the independent market updater.
 *
 * The updater is a thin orchestration layer over slice 1: it fetches the index
 * through an injected function, verifies it with `verify_manifest`, downloads
 * each payload into the installer's quarantine area and delegates the rest to
 * `MarketInstaller`. All trust decisions therefore stay in one place.
 */

#include <falcon/drives/market_updater.hpp>

#include <filesystem>
#include <fstream>
#include <utility>

namespace falcon::drives {
namespace {

namespace fs = std::filesystem;

bool is_remote(const std::string& url) {
    const std::string scheme = "http://";
    const std::string scheme_https = "https://";
    if (url.rfind(scheme, 0) == 0) return true;
    if (url.rfind(scheme_https, 0) == 0) return true;
    return false;
}

} // namespace

MarketUpdater::MarketUpdater(MarketInstaller& installer, MarketFetchFn fetch)
    : installer_(installer), fetch_(std::move(fetch)) {}

void MarketUpdater::set_gate(MarketGateFn gate) {
    gate_ = std::move(gate);
}

ManifestStatus MarketUpdater::verify_index(const std::string& index_url) {
    if (!fetch_) return ManifestStatus::kDownloadFailed;
    const std::string text = fetch_(index_url);
    if (text.empty()) return ManifestStatus::kDownloadFailed;

    MarketManifest manifest;
    return verify_manifest(text, manifest);
}

UpdateReport MarketUpdater::run(const std::string& index_url) {
    UpdateReport report;
    report.index_url = index_url;

    if (!fetch_) {
        report.status = ManifestStatus::kDownloadFailed;
        report.failures.push_back("index: no fetch function available");
        return report;
    }

    const std::string text = fetch_(index_url);
    if (text.empty()) {
        report.status = ManifestStatus::kDownloadFailed;
        report.failures.push_back("index: fetch failed: " + index_url);
        return report;
    }

    MarketManifest manifest;
    report.status = verify_manifest(text, manifest);
    if (report.status != ManifestStatus::kOk) return report;

    // Downloads land next to the installer's audit record, inside the
    // quarantine area: nothing the updater writes can be reached by the
    // running application's plugin loader.
    const fs::path incoming = fs::path(installer_.record_path()).parent_path() /
                              ".incoming";
    std::error_code ec;
    fs::create_directories(incoming, ec);

    for (const MarketPluginEntry& entry : manifest.plugins) {
        MarketPluginEntry staged_entry = entry;

        if (!entry.url.empty() && is_remote(entry.url)) {
            // Remote payload: download it first, then point the installer at
            // the staged copy. The name is derived from the entry so that two
            // plugins shipped under the same file name cannot clobber each
            // other inside the shared staging directory.
            const std::string body = fetch_(entry.url);
            if (body.empty()) {
                report.failures.push_back(entry.name + ": download failed: " + entry.url);
                continue;
            }
            const std::string target = entry.payload_path.empty()
                                           ? entry.name + "-" + entry.version + ".payload"
                                           : fs::path(entry.payload_path).filename().string();
            // A manifest-supplied name must stay a bare file name inside the
            // quarantine directory; reject separators and dot components.
            if (target.empty() || target == "." || target == ".." ||
                target.find('/') != std::string::npos ||
                target.find('\\') != std::string::npos) {
                report.failures.push_back(entry.name + ": invalid payload name");
                continue;
            }
            const fs::path staged_file = incoming / target;
            {
                std::ofstream out(staged_file, std::ios::binary | std::ios::trunc);
                if (!out) {
                    report.failures.push_back(entry.name + ": stage failed: " + target);
                    continue;
                }
                out.write(body.data(), static_cast<std::streamsize>(body.size()));
                if (!out) {
                    report.failures.push_back(entry.name + ": stage failed: " + target);
                    continue;
                }
            }
            staged_entry.payload_path = staged_file.string();
        } else if (!entry.payload_path.empty()) {
            // Local source (already staged by a caller or shipped next to the
            // index): hand it to the installer untouched.
            staged_entry.payload_path = entry.payload_path;
        } else {
            report.failures.push_back(entry.name + ": no payload source");
            continue;
        }

        if (gate_ && !gate_(staged_entry, manifest.publisher_id)) {
            report.failures.push_back(entry.name + ": permission denied");
            if (fs::path(staged_entry.payload_path).parent_path() == incoming) {
                fs::remove(staged_entry.payload_path, ec);
            }
            continue;
        }

        const InstallResult result = installer_.install(staged_entry);
        if (fs::path(staged_entry.payload_path).parent_path() == incoming) {
            fs::remove(staged_entry.payload_path, ec);
        }
        if (result.status != ManifestStatus::kOk) {
            report.failures.push_back(entry.name + ": " + result.message);
            continue;
        }
        report.installed_paths.push_back(result.installed_path);
    }

    report.partial = !report.failures.empty();
    return report;
}

} // namespace falcon::drives
