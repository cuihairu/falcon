/**
 * @file swarm_source_provider_test.cpp
 * @brief P2SP query-source provider unit tests (P2SP-S3-001, §10.4 query
 *        injection + §10.5 NAT filter + §11 query-failure backoff).
 *
 * swarm_source_provider.cpp compiles directly into the test target (header
 * only dependency: nlohmann_json). parse_sources / node_source_usable are
 * driven as pure static functions; sources_for backoff semantics via a
 * QueryFn fake (no network).
 */

#include "daemon/swarm_source_provider.hpp"

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace {

using falcon::daemon::SwarmSourceProvider;
using json = nlohmann::json;

const std::string kShaHex(64, 'a');  // lowercase 64-hex (valid form)

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

/// node source entry (§16 wire shape: type/node_id + advertise{addr, direct})
json node_source(const std::string& node_id, const std::string& addr,
                 bool direct) {
    return json{{"type", "node"},
                {"node_id", node_id},
                {"advertise", json{{"addr", addr}, {"direct", direct}}}};
}

json url_source(const std::string& url) {
    return json{{"type", "url"}, {"url", url}};
}

/// QueryFn fake: scripted replies + failure counting.
class FakeQuery {
public:
    explicit FakeQuery(std::deque<int> codes) : codes_(std::move(codes)) {}

    int operator()(const std::string& /*sha256_hex*/, json* result) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++calls_;
        if (codes_.empty()) return 0;  // stay-successful after script ends
        const int code = codes_.front();
        codes_.pop_front();
        if (code == 0 && result) *result = payload_;
        return code;
    }

    void set_payload(json payload) {
        std::lock_guard<std::mutex> lock(mutex_);
        payload_ = std::move(payload);
    }
    std::uint32_t calls() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return calls_;
    }

private:
    std::deque<int> codes_;
    json payload_ = json::object();
    mutable std::mutex mutex_;
    std::uint32_t calls_ = 0;
};

// ---------------------------------------------------------------------------
// parse_sources (pure)
// ---------------------------------------------------------------------------

TEST(SwarmSourceProviderParse, NodeSourceExpandsToBySha256Url) {
    const json result = json{
        {"sha256", kShaHex},
        {"sources", json::array({node_source("peer-1", "192.168.1.10:7801", true)})}};
    const auto urls = SwarmSourceProvider::parse_sources(result, kShaHex, "self");
    ASSERT_EQ(urls.size(), 1u);
    EXPECT_EQ(urls[0], "http://192.168.1.10:7801/by-sha256/" + kShaHex);
}

TEST(SwarmSourceProviderParse, NatNodeAndOwnNodeSkipped) {
    const json result = json{
        {"sha256", kShaHex},
        {"sources",
         json::array({
             node_source("behind-nat", "10.0.0.5:7801", false),  // direct=false
             node_source("self", "192.168.1.9:7801", true),      // own node
             node_source("no-adv", "", true),  // advertise absent -> filtered
             url_source("http://mirror.test/f.bin"),
         })}};
    const auto urls = SwarmSourceProvider::parse_sources(result, kShaHex, "self");
    ASSERT_EQ(urls.size(), 1u);
    EXPECT_EQ(urls[0], "http://mirror.test/f.bin");
}

TEST(SwarmSourceProviderParse, UrlSourcePassthroughAndDedup) {
    const json result = json{
        {"sha256", kShaHex},
        {"sources",
         json::array({
             url_source("http://mirror.test/f.bin"),
             url_source("http://mirror.test/f.bin"),  // exact dup
             url_source("ftp://nope/f.bin"),          // non-http filtered
             url_source("http://other.test/f.bin"),
         })}};
    const auto urls = SwarmSourceProvider::parse_sources(result, kShaHex, "self");
    ASSERT_EQ(urls.size(), 2u);
    EXPECT_EQ(urls[0], "http://mirror.test/f.bin");
    EXPECT_EQ(urls[1], "http://other.test/f.bin");
}

TEST(SwarmSourceProviderParse, MalformedShapesCollapseToEmpty) {
    EXPECT_TRUE(SwarmSourceProvider::parse_sources(json::array(), kShaHex, "s").empty());
    EXPECT_TRUE(
        SwarmSourceProvider::parse_sources(json{{"sha256", kShaHex}}, kShaHex, "s").empty());
    const json result = json{
        {"sources", json::array({json{{"type", "unknown"}},
                                 json{{"type", "url"}, {"url", 42}},
                                 7})}};
    EXPECT_TRUE(SwarmSourceProvider::parse_sources(result, kShaHex, "s").empty());
}

// ---------------------------------------------------------------------------
// sources_for (backoff semantics via fake QueryFn)
// ---------------------------------------------------------------------------

TEST(SwarmSourceProviderBackoff, SuccessReturnsUrlsAndClearsFailures) {
    FakeQuery fq({0});
    fq.set_payload(json{
        {"sha256", kShaHex},
        {"sources", json::array({node_source("peer-1", "192.168.1.10:7801", true)})}});
    SwarmSourceProvider provider(
        [&](const std::string& sha, json* r) { return fq(sha, r); }, "self");

    const auto urls = provider.sources_for(kShaHex);
    ASSERT_EQ(urls.size(), 1u);
    EXPECT_EQ(provider.consecutive_failures(), 0u);
    EXPECT_EQ(provider.suppressed_until(), std::chrono::steady_clock::time_point{});
}

TEST(SwarmSourceProviderBackoff, FailureCollapsesToEmptyAndSuppresses) {
    FakeQuery fq({-1});
    SwarmSourceProvider provider(
        [&](const std::string& sha, json* r) { return fq(sha, r); }, "self");

    EXPECT_TRUE(provider.sources_for(kShaHex).empty());
    EXPECT_EQ(provider.consecutive_failures(), 1u);
    // Suppressed: no network traffic (call count does not advance).
    EXPECT_TRUE(provider.sources_for(kShaHex).empty());
    EXPECT_EQ(fq.calls(), 1u);
    // Suppression window is the first backoff step (30s) +- slack.
    const auto until = provider.suppressed_until();
    const auto now = std::chrono::steady_clock::now();
    EXPECT_GE(until, now + std::chrono::seconds(25));
    EXPECT_LE(until, now + std::chrono::seconds(35));
}

TEST(SwarmSourceProviderBackoff, BackoffCountsFirstFailureOnlyUntilExpiry) {
    // While suppressed, further sources_for calls return empty WITHOUT
    // querying (no network) and WITHOUT advancing the failure counter —
    // the counter only grows when a real query fails after suppression
    // expires. The doubling cadence beyond the first step is time-bound
    // (30s wall) and unacceptable to wait in unit tests; the counter/
    // suppression bookkeeping contract is pinned here and by
    // FailureCollapsesToEmptyAndSuppresses.
    FakeQuery fq({-1, -1});
    SwarmSourceProvider provider(
        [&](const std::string& sha, json* r) { return fq(sha, r); }, "self");

    (void)provider.sources_for(kShaHex);           // failure #1 -> suppressed
    (void)provider.sources_for(kShaHex);           // suppressed: no query
    EXPECT_EQ(fq.calls(), 1u);
    EXPECT_EQ(provider.consecutive_failures(), 1u);
}

TEST(SwarmSourceProviderBackoff, NullQueryCollapsesToEmpty) {
    SwarmSourceProvider provider(nullptr, "self");
    EXPECT_TRUE(provider.sources_for(kShaHex).empty());
}

// ---------------------------------------------------------------------------
// node_source_usable edge cases
// ---------------------------------------------------------------------------

TEST(SwarmSourceProviderUsable, RequiresAdvertiseAddrAndDirect) {
    EXPECT_TRUE(SwarmSourceProvider::node_source_usable(
        node_source("p", "127.0.0.1:7000", true)));
    EXPECT_FALSE(SwarmSourceProvider::node_source_usable(
        node_source("p", "127.0.0.1:7000", false)));
    EXPECT_FALSE(SwarmSourceProvider::node_source_usable(
        node_source("p", "no-port", true)));
    EXPECT_FALSE(SwarmSourceProvider::node_source_usable(json{{"type", "node"}}));
    EXPECT_FALSE(SwarmSourceProvider::node_source_usable(
        json{{"advertise", json{{"addr", "1.2.3.4:5"}}}}));  // no direct flag
}

}  // namespace
