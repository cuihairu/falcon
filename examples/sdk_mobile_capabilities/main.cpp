// MOB-010: runtime capability probe for a mobile-oriented protocol build.
// Uses only installed public SDK headers and Falcon::download; prints and
// verifies the declared protocol set, URL support and disabled-protocol
// admission errors, then writes a JSON report for the build verifier.
#include <falcon/download.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/exceptions.hpp>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace {

std::string json_quote(const std::string& value) {
    std::string out = "\"";
    for (char c : value) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

std::set<std::string> split_csv(const std::string& text) {
    std::set<std::string> result;
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto comma = text.find(',', start);
        const auto end = comma == std::string::npos ? text.size() : comma;
        if (end > start) result.insert(text.substr(start, end - start));
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return result;
}

// Map a URL scheme to the registered protocol name reported by
// DownloadEngine::get_supported_protocols().
std::string protocol_of_url(const std::string& url) {
    const auto pos = url.find("://");
    const auto scheme = pos == std::string::npos ? std::string{} : url.substr(0, pos);
    if (scheme == "http" || scheme == "https") return "http";
    if (scheme == "ftp" || scheme == "ftps") return "ftp";
    if (scheme == "dav" || scheme == "davs") return "webdav";
    if (scheme == "meta4" || scheme == "metalink") return "metalink";
    if (scheme == "magnet") return "bittorrent";
    return scheme;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::cerr << "usage: sdk_mobile_capabilities <expected-protocols-csv> "
                     "<probe-urls-csv> <report.json>\n";
        return 2;
    }
    const auto expected = split_csv(argv[1]);
    std::vector<std::string> probe_urls;
    {
        std::size_t start = 0;
        while (start <= std::string(argv[2]).size()) {
            const std::string text = argv[2];
            const auto comma = text.find(',', start);
            const auto end = comma == std::string::npos ? text.size() : comma;
            if (end > start) probe_urls.push_back(text.substr(start, end - start));
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
    }
    const std::string report_path = argv[3];

    auto engine = falcon::create_download_engine();
    auto protocols = engine->get_supported_protocols();
    std::sort(protocols.begin(), protocols.end());
    const std::set<std::string> declared(protocols.begin(), protocols.end());
    if (declared != expected) {
        std::cerr << "declared protocols differ from build options\n";
        for (const auto& p : protocols) std::cerr << "  declared: " << p << "\n";
        for (const auto& p : expected) std::cerr << "  expected: " << p << "\n";
        return 1;
    }

    std::ofstream report(report_path, std::ios::binary | std::ios::trunc);
    if (!report) {
        std::cerr << "cannot open report: " << report_path << "\n";
        return 1;
    }
    report << "{\"protocols\":[";
    for (std::size_t i = 0; i < protocols.size(); ++i) {
        if (i) report << ',';
        report << json_quote(protocols[i]);
    }
    report << "],\"url_checks\":[";
    bool first = true;
    for (const auto& url : probe_urls) {
        const auto protocol = protocol_of_url(url);
        const bool supported = engine->is_url_supported(url);
        if (supported != (expected.count(protocol) != 0)) {
            std::cerr << "is_url_supported mismatch for " << url << "\n";
            return 1;
        }
        std::string error;
        if (!supported) {
            falcon::DownloadOptions options;
            options.output_directory = ".";
            options.max_retries = 0;
            try {
                (void)engine->add_task(url, options);
                std::cerr << "disabled protocol accepted task: " << url << "\n";
                return 1;
            } catch (const falcon::UnsupportedProtocolException& e) {
                error = e.what();
                if (error.find("No handler for URL") == std::string::npos) {
                    std::cerr << "unexpected error for disabled protocol: " << error << "\n";
                    return 1;
                }
            }
        }
        if (!first) report << ',';
        first = false;
        report << "{\"url\":" << json_quote(url) << ",\"protocol\":" << json_quote(protocol)
               << ",\"supported\":" << (supported ? "true" : "false")
               << ",\"error\":" << json_quote(error) << '}';
    }
    report << "]}\n";
    report.flush();
    if (!report) return 1;
    std::cout << "MOB-010 capabilities=" << protocols.size()
              << "; probes=" << probe_urls.size() << "\n";
    return 0;
}
