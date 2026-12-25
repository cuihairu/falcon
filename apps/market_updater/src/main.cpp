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

#include <falcon/drives/market_updater.hpp>

#include <nlohmann/json.hpp>

#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#ifdef FALCON_HAS_CURL
#include <curl/curl.h>
#endif

namespace {

struct Args {
    std::string index;
    std::string plugins_dir;
    std::string quarantine_dir;
    std::string json_path;
    bool help = false;
};

void print_usage(std::ostream& os) {
    os << "falcon-market-updater --index <url-or-file> --plugins-dir <dir>\n"
          "                        [--quarantine <dir>] [--json <path>]\n\n"
          "  --index         Market index URL (http/https) or local JSON file\n"
          "  --plugins-dir   Directory promoted plugins are placed into\n"
          "  --quarantine    Staging area (default: <plugins-dir>/.quarantine)\n"
          "  --json          Also write the JSON report to this file\n"
          "  -h, --help      Show this help\n";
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
