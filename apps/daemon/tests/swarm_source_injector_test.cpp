/**
 * @file swarm_source_injector_test.cpp
 * @brief P2SP-S3-003 §3 dynamic source-joining injector unit tests: a
 *        `falcon.swarm.onResourceAdded` notification is mapped to fetch URLs
 *        with the query plane's §10.5 filter and routed through the InjectFn
 *        seam (production: SegmentedPuller::add_source_for_resource).
 *
 * swarm_source_injector.cpp compiles straight into the test target; the puller
 * registry is in-memory, so the whole decide-and-route step is driven with a
 * recording InjectFn (zero network).
 */

#include "daemon/swarm_source_injector.hpp"

#include "daemon/swarm_source_provider.hpp"

#include <falcon/pull/segmented_puller.hpp>

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include <cctype>
#include <string>
#include <vector>

namespace {

using falcon::daemon::SwarmSourceInjector;
using falcon::protocols::PullSource;
using json = nlohmann::json;

const std::string kShaHex(64, 'a');  // lowercase 64-hex (valid form)

json node_source(const std::string& node_id, const std::string& addr,
                 bool direct) {
    return json{{"type", "node"},
                {"node_id", node_id},
                {"advertise", json{{"addr", addr}, {"direct", direct}}}};
}

json url_source(const std::string& url) {
    return json{{"type", "url"}, {"url", url}};
}

/// Recording InjectFn: captures (sha256, url) in arrival order and counts
/// acceptances. Mirrors the production seam contract.
struct RecordingInject {
    int operator()(const std::string& sha, const PullSource& source) {
        ++calls;
        calls_by_sha.push_back(sha);
        urls.push_back(source.url);
        return accepts;
    }
    std::vector<std::string> calls_by_sha;
    std::vector<std::string> urls;
    int calls = 0;
    int accepts = 1;  // per-source return value (1 = registry accepted)
};

/// Convenience: feed one notification through a fresh injector.
int notify(const std::string& method, const json& params,
           const std::string& own_node_id, RecordingInject* rec) {
    SwarmSourceInjector injector(own_node_id,
                                 [&](const std::string& sha,
                                     const PullSource& s) { return (*rec)(sha, s); });
    return injector.handle_notification(method, params);
}

// ---------------------------------------------------------------------------
// Routing: method + hash gates
// ---------------------------------------------------------------------------

TEST(SwarmSourceInjector, NonResourceAddedMethodIgnored) {
    RecordingInject rec;
    const int n = notify("falcon.swarm.onResourceExpired",
                         json{{"sha256", kShaHex},
                              {"sources", json::array({node_source("p", "1.2.3.4:5", true)})}},
                         "self", &rec);
    EXPECT_EQ(n, 0);
    EXPECT_EQ(rec.calls, 0);
}

TEST(SwarmSourceInjector, MissingShaIgnored) {
    RecordingInject rec;
    const int n = notify(SwarmSourceInjector::kResourceAdded,
                         json{{"sources", json::array({url_source("http://x.test/f")})}},
                         "self", &rec);
    EXPECT_EQ(n, 0);
    EXPECT_EQ(rec.calls, 0);
}

TEST(SwarmSourceInjector, NonShaHashIgnored) {
    RecordingInject rec;
    const int n = notify(SwarmSourceInjector::kResourceAdded,
                         json{{"sha256", "not-a-hash"},
                              {"sources", json::array({url_source("http://x.test/f")})}},
                         "self", &rec);
    EXPECT_EQ(n, 0);
    EXPECT_EQ(rec.calls, 0);
}

TEST(SwarmSourceInjector, NonObjectParamsIgnored) {
    RecordingInject rec;
    const int n = notify(SwarmSourceInjector::kResourceAdded,
                         json::array({1, 2, 3}), "self", &rec);
    EXPECT_EQ(n, 0);
    EXPECT_EQ(rec.calls, 0);
}

// ---------------------------------------------------------------------------
// Mapping: node expansion / url passthrough / §10.5 filter / dedup
// ---------------------------------------------------------------------------

TEST(SwarmSourceInjector, NodeSourceExpandedToBySha256Url) {
    RecordingInject rec;
    const int n = notify(SwarmSourceInjector::kResourceAdded,
                         json{{"sha256", kShaHex},
                              {"sources", json::array({node_source("peer-1", "192.168.1.10:7801", true)})}},
                         "self", &rec);
    EXPECT_EQ(n, 1);
    ASSERT_EQ(rec.urls.size(), 1u);
    EXPECT_EQ(rec.urls[0], "http://192.168.1.10:7801/by-sha256/" + kShaHex);
    ASSERT_EQ(rec.calls_by_sha.size(), 1u);
    EXPECT_EQ(rec.calls_by_sha[0], kShaHex);
}

TEST(SwarmSourceInjector, NatAndOwnNodeFiltered) {
    RecordingInject rec;
    const int n = notify(SwarmSourceInjector::kResourceAdded,
                         json{{"sha256", kShaHex},
                              {"sources",
                               json::array({
                                   node_source("behind-nat", "10.0.0.5:7801", false),
                                   node_source("self", "192.168.1.9:7801", true),
                                   url_source("http://mirror.test/f.bin"),
                               })}},
                         "self", &rec);
    EXPECT_EQ(n, 1);
    ASSERT_EQ(rec.urls.size(), 1u);
    EXPECT_EQ(rec.urls[0], "http://mirror.test/f.bin");
}

TEST(SwarmSourceInjector, UrlPassthroughAndDedup) {
    RecordingInject rec;
    const int n = notify(SwarmSourceInjector::kResourceAdded,
                         json{{"sha256", kShaHex},
                              {"sources",
                               json::array({
                                   url_source("http://mirror.test/f.bin"),
                                   url_source("http://mirror.test/f.bin"),  // dup
                                   url_source("ftp://nope/f.bin"),          // non-http
                                   url_source("http://other.test/f.bin"),
                               })}},
                         "self", &rec);
    EXPECT_EQ(n, 2);
    ASSERT_EQ(rec.urls.size(), 2u);
    EXPECT_EQ(rec.urls[0], "http://mirror.test/f.bin");
    EXPECT_EQ(rec.urls[1], "http://other.test/f.bin");
}

TEST(SwarmSourceInjector, UppercaseHashNormalizedBeforeInject) {
    std::string upper_hex = kShaHex;
    for (auto& c : upper_hex) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    RecordingInject rec;
    const int n = notify(SwarmSourceInjector::kResourceAdded,
                         json{{"sha256", upper_hex},
                              {"sources", json::array({node_source("peer-1", "1.2.3.4:5", true)})}},
                         "self", &rec);
    EXPECT_EQ(n, 1);
    ASSERT_EQ(rec.calls_by_sha.size(), 1u);
    EXPECT_EQ(rec.calls_by_sha[0], kShaHex);  // injected lowercase
    ASSERT_EQ(rec.urls.size(), 1u);
    EXPECT_EQ(rec.urls[0], "http://1.2.3.4:5/by-sha256/" + kShaHex);
}

TEST(SwarmSourceInjector, NoRunningPullReturnsZeroAcceptances) {
    RecordingInject rec;
    rec.accepts = 0;  // puller registry rejects: no pull for this resource
    const int n = notify(SwarmSourceInjector::kResourceAdded,
                         json{{"sha256", kShaHex},
                              {"sources", json::array({url_source("http://x.test/f")})}},
                         "self", &rec);
    EXPECT_EQ(n, 0);           // nothing accepted
    EXPECT_EQ(rec.calls, 1);   // but the source was still offered
}

}  // namespace