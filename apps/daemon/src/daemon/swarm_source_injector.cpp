#include "daemon/swarm_source_injector.hpp"

#include "daemon/swarm_source_provider.hpp"

#include <algorithm>
#include <cctype>

namespace falcon::daemon {

namespace {

std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

}  // namespace

SwarmSourceInjector::SwarmSourceInjector(std::string own_node_id,
                                         InjectFn inject)
    : own_node_id_(std::move(own_node_id)), inject_(std::move(inject)) {}

int SwarmSourceInjector::handle_notification(const std::string& method,
                                             const nlohmann::json& params) {
    if (method != kResourceAdded || !inject_) return 0;
    if (!params.is_object()) return 0;

    const auto sha = params.find("sha256");
    if (sha == params.end() || !sha->is_string()) return 0;
    // The puller registry and the by-sha256 URL path are lowercase-64-hex;
    // normalize before validating so an uppercase announce is not dropped.
    const std::string sha256 = to_lower_ascii(sha->get<std::string>());
    if (!falcon::protocols::SegmentedPuller::is_sha256_hex(sha256)) return 0;

    // The onResourceAdded params carry the same `sources` array shape as a
    // query result, so the query plane's §10.5 filter + by-sha256 expansion
    // serves both paths unchanged.
    const std::vector<std::string> urls =
        SwarmSourceProvider::parse_sources(params, sha256, own_node_id_);

    int injected = 0;
    for (const auto& url : urls) {
        falcon::protocols::PullSource source;
        source.kind = falcon::protocols::PullSource::Kind::SwarmNode;
        source.url = url;
        source.origin = url;
        source.accept_ranges = true;
        injected += inject_(sha256, source);
    }
    return injected;
}

}  // namespace falcon::daemon