/**
 * @file main.cpp
 * @brief Standalone market updater CLI (PLUGIN-MARKET-001, slice 2)
 *
 * Runs the fetch -> verify -> install chain as its own process. The running
 * application never loads a freshly downloaded library; this binary only
 * places verified payloads into the plugin directory and reports what it did
 * as JSON on stdout. Exit code 0 means every plugin in the index installed,
 * 2 means the index could not be fetched or verified, 1 means at least one
 * plugin failed.
 */

#include <falcon/drives/catalog_release_installer.hpp>
#include <falcon/drives/market_index.hpp>
#include <falcon/drives/market_permissions.hpp>
#include <falcon/drives/market_updater.hpp>
#include <falcon/drives/remote_catalog_browser.hpp>

#include <nlohmann/json.hpp>

#include <cstdio>
#include <ctime>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifdef FALCON_HAS_CURL
#include <curl/curl.h>
#endif

namespace {

struct Args {
    std::string index;
    std::string plugins_dir;
    std::string quarantine_dir;
    std::string json_path;
    // Publisher mode (PLUGIN-MARKET-001 slice 3)
    bool emit_index = false;
    std::string publisher_id;
    std::string key_hex;
    std::string key_file;
    std::string out_path;
    std::string url_prefix;
    std::vector<std::string> adds;  // "name=payload[@version]"
    bool yes = false;               // approve requested permissions
    bool install_release = false;   // PLUGCAT-003 signed catalog release mode
    bool readback = false;          // PLUGCAT-003 active version readback
    std::string catalog;
    std::string trust_roots;
    std::string confirmation;
    std::string plugin_id;
    std::string falcon_version;
    std::string now;
    bool help = false;
};

void print_usage(std::ostream& os) {
    os << "falcon-market-updater --index <url-or-file> --plugins-dir <dir>\n"
          "                        [--quarantine <dir>] [--json <path>]\n\n"
          "  --index         Market index URL (http/https) or local JSON file\n"
          "  --plugins-dir   Directory promoted plugins are placed into\n"
          "  --quarantine    Staging area (default: <plugins-dir>/.quarantine)\n"
          "  --json          Also write the JSON report to this file\n"
          "  --yes           Approve requested permissions and remember the\n"
          "                grant (<quarantine>/permissions.json); without it,\n"
          "                only already-approved plugins install\n\n"
          "Publisher mode (sign a new index):\n"
          "  --emit-index    Build and sign an index instead of installing\n"
          "  --publisher-id  Publisher identity embedded in the index\n"
          "  --key-hex       64-hex Ed25519 private seed\n"
          "  --key-file      File containing the 64-hex seed\n"
          "  --add           name=payload_path[@version], repeatable\n"
          "  --url-prefix    Prefix for entry URLs (url = prefix + filename)\n"
          "  --out           Write the signed index here (default: stdout)\n"
          "  -h, --help      Show this help\n\n"
          "PLUGCAT-003 signed catalog release install:\n"
          "  --install-release  Verify and install one user-confirmed drives release\n"
          "  --catalog          Signed catalog URL or local JSON file\n"
          "  --trust-roots      Persisted trust root store JSON\n"
          "  --confirmation     Confirmation JSON produced by the desktop UI\n"
          "  --falcon-version   Host Falcon version (semver)\n"
          "  --now              ISO-8601 evaluation clock (optional)\n\n"
          "PLUGCAT-003 active version readback:\n"
          "  --readback         Read back installed active version and diagnostics\n"
          "  --plugin-id        Plugin identifier\n";
}

bool parse_args(int argc, char** argv, Args& args) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](std::string& out) -> bool {
            if (i + 1 >= argc) return false;
            out = argv[++i];
            return true;
        };
        if (a == "--index") {
            if (!next(args.index)) return false;
        } else if (a == "--plugins-dir") {
            if (!next(args.plugins_dir)) return false;
        } else if (a == "--quarantine") {
            if (!next(args.quarantine_dir)) return false;
        } else if (a == "--json") {
            if (!next(args.json_path)) return false;
        } else if (a == "--emit-index") {
            args.emit_index = true;
        } else if (a == "--publisher-id") {
            if (!next(args.publisher_id)) return false;
        } else if (a == "--key-hex") {
            if (!next(args.key_hex)) return false;
        } else if (a == "--key-file") {
            if (!next(args.key_file)) return false;
        } else if (a == "--out") {
            if (!next(args.out_path)) return false;
        } else if (a == "--url-prefix") {
            if (!next(args.url_prefix)) return false;
        } else if (a == "--add") {
            std::string v;
            if (!next(v)) return false;
            args.adds.push_back(std::move(v));
        } else if (a == "--yes") {
            args.yes = true;
        } else if (a == "--install-release") {
            args.install_release = true;
        } else if (a == "--readback") {
            args.readback = true;
        } else if (a == "--catalog") {
            if (!next(args.catalog)) return false;
        } else if (a == "--trust-roots") {
            if (!next(args.trust_roots)) return false;
        } else if (a == "--confirmation") {
            if (!next(args.confirmation)) return false;
        } else if (a == "--plugin-id") {
            if (!next(args.plugin_id)) return false;
        } else if (a == "--falcon-version") {
            if (!next(args.falcon_version)) return false;
        } else if (a == "--now") {
            if (!next(args.now)) return false;
        } else if (a == "-h" || a == "--help") {
            args.help = true;
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", a.c_str());
            return false;
        }
    }
    return true;
}

bool is_remote(const std::string& url) {
    return url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0;
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

#ifdef FALCON_HAS_CURL
std::size_t write_body_cb(char* ptr, std::size_t size, std::size_t nmemb,
                          void* userdata) {
    auto* body = static_cast<std::string*>(userdata);
    const std::size_t bytes = size * nmemb;
    body->append(ptr, bytes);
    return bytes;
}

std::string curl_get(const std::string& url) {
    static const bool kInit = [] {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        return true;
    }();
    (void)kInit;

    CURL* handle = curl_easy_init();
    if (!handle) return {};
    std::string body;
    curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, write_body_cb);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(handle, CURLOPT_TIMEOUT, 30L);
    const CURLcode rc = curl_easy_perform(handle);
    long http_code = 0;
    curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(handle);
    if (rc != CURLE_OK || http_code / 100 != 2) return {};
    return body;
}
#endif

falcon::drives::MarketFetchFn make_fetch() {
    return [](const std::string& url) -> std::string {
#ifdef FALCON_HAS_CURL
        if (is_remote(url)) return curl_get(url);
#else
        if (is_remote(url)) return {};
#endif
        return read_file(url);
    };
}

falcon::drives::CatalogFetchFn make_catalog_fetch() {
    return [](const std::string& url,
              std::string& body,
              std::string& error) {
#ifdef FALCON_HAS_CURL
        if (is_remote(url)) {
            body = curl_get(url);
            if (body.empty()) {
                error = "remote_fetch_failed";
                return false;
            }
            return true;
        }
#endif
        std::ifstream in(url, std::ios::binary);
        if (!in.is_open()) {
            error = "local_file_unreadable";
            return false;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        body = ss.str();
        return true;
    };
}

std::string current_now_iso() {
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char buf[32] = {};
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return std::string(buf);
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

/// Publisher mode: build and sign an index document.
static int run_emit_index(const Args& args) {
    std::string key = args.key_hex;
    if (key.empty() && !args.key_file.empty()) {
        key = read_file(args.key_file);
        const auto b = key.find_first_not_of(" \t\r\n");
        const auto e = key.find_last_not_of(" \t\r\n");
        key = (b == std::string::npos) ? std::string{}
                                       : key.substr(b, e - b + 1);
    }
    if (args.publisher_id.empty() || key.empty() || args.adds.empty()) {
        std::fprintf(stderr,
                     "--emit-index requires --publisher-id, --key-hex/--key-file "
                     "and at least one --add\n");
        return 2;
    }

    std::vector<falcon::drives::IndexEntry> entries;
    for (const std::string& add : args.adds) {
        const auto eq = add.find('=');
        if (eq == std::string::npos || eq == 0) {
            std::fprintf(stderr, "invalid --add (expected name=path[@version]): %s\n",
                         add.c_str());
            return 2;
        }
        falcon::drives::IndexEntry e;
        e.name = add.substr(0, eq);
        std::string rest = add.substr(eq + 1);
        // Optional "@version" suffix; the tail must start with a digit so a
        // plain '@' inside a Windows path is never misread.
        const auto at = rest.rfind('@');
        if (at != std::string::npos && at + 1 < rest.size() &&
            rest[at + 1] >= '0' && rest[at + 1] <= '9') {
            e.version = rest.substr(at + 1);
            rest = rest.substr(0, at);
        }
        if (e.version.empty()) e.version = "1.0.0";
        e.payload_path = rest;
        e.license = "Apache-2.0";
        e.permissions = {"network"};
        if (!args.url_prefix.empty()) {
            std::string prefix = args.url_prefix;
            if (prefix.back() != '/') prefix.push_back('/');
            const auto slash = rest.find_last_of("/\\");
            e.url = prefix + (slash == std::string::npos
                                  ? rest
                                  : rest.substr(slash + 1));
        }
        entries.push_back(std::move(e));
    }

    falcon::drives::MarketIndexBuilder builder(args.publisher_id);
    const falcon::drives::IndexResult result = builder.build(entries, key);
    if (result.status != falcon::drives::ManifestStatus::kOk) {
        std::fprintf(stderr, "emit-index failed (%s): %s\n",
                     status_name(result.status), result.message.c_str());
        return 2;
    }

    if (args.out_path.empty()) {
        std::cout << result.index_json << "\n";
    } else {
        std::ofstream out(args.out_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            std::fprintf(stderr, "cannot write %s\n", args.out_path.c_str());
            return 2;
        }
        out << result.index_json << "\n";
        std::fprintf(stdout, "index written: %s (public key %s)\n",
                     args.out_path.c_str(), result.public_key_hex.c_str());
    }
    return 0;
}

/// PLUGCAT-003: independent install of one user-confirmed signed catalog release.
static int run_install_release(const Args& args) {
    if (args.catalog.empty() || args.trust_roots.empty() ||
        args.plugins_dir.empty() || args.confirmation.empty()) {
        std::fprintf(stderr,
                     "--install-release requires --catalog, --trust-roots, "
                     "--confirmation and --plugins-dir\n");
        return 2;
    }
    std::string quarantine = args.quarantine_dir;
    if (quarantine.empty()) quarantine = args.plugins_dir + "/.quarantine";
    const std::string now = args.now.empty() ? current_now_iso() : args.now;

    const auto fetch = make_catalog_fetch();
    falcon::drives::RemoteCatalogBrowser browser(args.trust_roots, fetch, now);
    std::string load_error;
    if (!browser.load(load_error)) {
        std::fprintf(stderr, "trust root store rejected: %s\n", load_error.c_str());
        return 2;
    }
    falcon::drives::CatalogReleaseInstaller installer(
        browser, fetch, args.plugins_dir, quarantine, now, args.falcon_version);

    std::string parse_error;
    falcon::drives::CatalogInstallConfirmation confirmation;
    if (!falcon::drives::parse_confirmation(read_file(args.confirmation),
                                            confirmation, parse_error)) {
        std::fprintf(stderr, "invalid confirmation: %s\n", parse_error.c_str());
        return 2;
    }
    if (confirmation.catalog_url != args.catalog) {
        std::fprintf(stderr, "confirmation catalog differs from --catalog\n");
        return 2;
    }
    std::string confirm_error;
    if (!installer.confirm(confirmation, confirm_error)) {
        std::fprintf(stderr, "confirmation rejected: %s\n", confirm_error.c_str());
        return 2;
    }
    const auto outcome = installer.install(confirmation.confirmation_id);
    nlohmann::json doc;
    doc["status"] = falcon::drives::catalog_install_status_name(outcome.status);
    doc["reason_code"] = outcome.reason_code;
    doc["message"] = outcome.message;
    doc["live_path"] = outcome.live_path;
    doc["active_version"] = outcome.active_version;
    doc["restart_required"] = outcome.restart_required;
    doc["diagnostic_path"] = outcome.diagnostic_path;
    const std::string text = doc.dump(2);
    std::cout << text << "\n";
    if (!args.json_path.empty()) {
        std::ofstream out(args.json_path, std::ios::trunc);
        out << text << "\n";
    }
    if (outcome.status == falcon::drives::CatalogInstallStatus::Ok) return 0;
    if (outcome.status == falcon::drives::CatalogInstallStatus::CatalogRejected ||
        outcome.status == falcon::drives::CatalogInstallStatus::ConfirmationChanged ||
        outcome.status == falcon::drives::CatalogInstallStatus::ConfirmationRequired ||
        outcome.status == falcon::drives::CatalogInstallStatus::IncompatibleRelease ||
        outcome.status == falcon::drives::CatalogInstallStatus::ReleaseNotFound) {
        return 2;
    }
    return 1;
}

/// PLUGCAT-003: read back the active version and failure diagnostics after restart.
static int run_readback(const Args& args) {
    if (args.plugin_id.empty() || args.plugins_dir.empty()) {
        std::fprintf(stderr, "--readback requires --plugin-id and --plugins-dir\n");
        return 2;
    }
    std::string quarantine = args.quarantine_dir;
    if (quarantine.empty()) quarantine = args.plugins_dir + "/.quarantine";
    const std::string now = args.now.empty() ? current_now_iso() : args.now;
    falcon::drives::RemoteCatalogBrowser browser(args.trust_roots, {}, now);
    falcon::drives::CatalogReleaseInstaller installer(
        browser, {}, args.plugins_dir, quarantine, now, args.falcon_version);
    std::string version;
    std::string diagnostic;
    const bool ok = installer.readback_active_version(args.plugin_id, {},
                                                      version, diagnostic);
    nlohmann::json doc;
    doc["plugin_id"] = args.plugin_id;
    doc["ok"] = ok;
    doc["version"] = version;
    doc["diagnostic"] = diagnostic;
    doc["diagnostic_path"] = installer.diagnostic_path();
    const std::string text = doc.dump(2);
    std::cout << text << "\n";
    if (!args.json_path.empty()) {
        std::ofstream out(args.json_path, std::ios::trunc);
        out << text << "\n";
    }
    return ok ? 0 : 1;
}

int main(int argc, char** argv) {
    Args args;
    if (!parse_args(argc, argv, args)) {
        print_usage(std::cerr);
        return 2;
    }
    if (args.help) {
        print_usage(std::cout);
        return 0;
    }
    if (args.emit_index) {
        return run_emit_index(args);
    }
    if (args.install_release) {
        return run_install_release(args);
    }
    if (args.readback) {
        return run_readback(args);
    }
    if (args.index.empty() || args.plugins_dir.empty()) {
        std::fprintf(stderr, "--index and --plugins-dir are required\n");
        print_usage(std::cerr);
        return 2;
    }
    if (args.quarantine_dir.empty()) {
        args.quarantine_dir = args.plugins_dir + "/.quarantine";
    }

    falcon::drives::MarketInstaller installer(args.plugins_dir,
                                              args.quarantine_dir);
    falcon::drives::MarketUpdater updater(installer, make_fetch());

    // Permission gate (PLUGIN-MARKET-001 slice 4): --yes grants and records
    // each request; otherwise only previously approved (plugin, publisher,
    // permission-superset) installs pass.
    falcon::drives::MarketPermissionStore permission_store(
        args.quarantine_dir + "/permissions.json");
    updater.set_gate([&](const falcon::drives::MarketPluginEntry& entry,
                         const std::string& publisher_id) {
        std::vector<std::string> permissions;
        permissions.reserve(entry.permissions.size());
        for (const auto& perm : entry.permissions) {
            permissions.push_back(perm.name);
        }
        if (args.yes) {
            permission_store.approve(entry.name, publisher_id, permissions);
            return true;
        }
        return permission_store.approved(entry.name, publisher_id, permissions);
    });

    const falcon::drives::UpdateReport report = updater.run(args.index);

    nlohmann::json doc;
    doc["index"] = report.index_url;
    doc["status"] = status_name(report.status);
    doc["partial"] = report.partial;
    doc["installed"] = report.installed_paths;
    doc["failures"] = report.failures;
    doc["record"] = installer.record_path();

    const std::string text = doc.dump(2);
    std::cout << text << "\n";
    if (!args.json_path.empty()) {
        std::ofstream out(args.json_path, std::ios::trunc);
        out << text << "\n";
    }

    if (report.status != falcon::drives::ManifestStatus::kOk) return 2;
    return report.failures.empty() ? 0 : 1;
}
