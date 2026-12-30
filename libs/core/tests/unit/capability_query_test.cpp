// SDK-005: layered capability queries with explicit denial reasons and
// engine admission enforcement (tasks cannot bypass policy via registered handlers).

#include <falcon/capability_query.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/transfer_protocol.hpp>

#include <gtest/gtest.h>

#include <memory>
#include <set>
#include <string>
#include <vector>

namespace falcon {
namespace {

class DummyTransferProtocol final : public ITransferProtocol {
public:
    std::string protocol_name() const override { return "memory"; }
    std::vector<std::string> supported_schemes() const override { return {"memory"}; }
    bool can_handle(const std::string& url) const override {
        return url.rfind("memory://", 0) == 0;
    }
    FileInfo get_file_info(const std::string& url, const DownloadOptions&) override {
        FileInfo info;
        info.url = url;
        info.filename = "memory.bin";
        info.total_size = 1;
        return info;
    }
    std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters&) override {
        return nullptr;
    }
};

TEST(CapabilityQueryTest, DenialLayersAreOrderedBuildThenPolicyThenTask) {
    InstanceConfigCapabilities build;
    build.enabled_protocols = {"http", "https"};
    build.p2p_enabled = false;
    build.media_enabled = false;

    CapabilityPolicy policy(build, {"protocol:https", "p2p.*"},
                            /*require_task_authorization=*/true);

    const auto not_compiled = policy.query(CapabilityRequest{"protocol:ftp"});
    EXPECT_FALSE(not_compiled.allowed);
    EXPECT_EQ(not_compiled.denied_by, CapabilityLayer::Build);
    EXPECT_EQ(not_compiled.reason_code, "not_compiled");
    EXPECT_STREQ(capability_layer_name(not_compiled.denied_by), "build");

    // Build precedes instance policy even when both deny.
    const auto build_first = policy.query(CapabilityRequest{"p2p.announce"});
    EXPECT_EQ(build_first.denied_by, CapabilityLayer::Build);

    const auto disabled = policy.query(CapabilityRequest{"protocol:https"});
    EXPECT_FALSE(disabled.allowed);
    EXPECT_EQ(disabled.denied_by, CapabilityLayer::InstancePolicy);
    EXPECT_EQ(disabled.reason_code, "policy_disabled");

    const auto unauthorized = policy.query(CapabilityRequest{"protocol:http"});
    EXPECT_FALSE(unauthorized.allowed);
    EXPECT_EQ(unauthorized.denied_by, CapabilityLayer::TaskAuthorization);
    EXPECT_EQ(unauthorized.reason_code, "not_authorized");

    const auto granted = policy.query(CapabilityRequest{"protocol:http"},
                                      {"protocol:*"});
    EXPECT_TRUE(granted.allowed);
    EXPECT_EQ(granted.reason_code, "allowed");
    EXPECT_EQ(granted.denied_by, CapabilityLayer::Effective);
}

TEST(CapabilityQueryTest, UrlSchemeAndHintResolveToProtocolCapability) {
    InstanceConfigCapabilities build;
    build.enabled_protocols = {"memory"};
    CapabilityPolicy policy(build);

    EXPECT_EQ(capability_for_url("MEMORY://payload"), "protocol:memory");
    EXPECT_EQ(capability_for_url("custom:blob", "memory"), "protocol:memory");
    EXPECT_TRUE(policy.query(CapabilityRequest{"", "MEMORY://payload"}).allowed);
    EXPECT_EQ(policy.query(CapabilityRequest{"", "dummy://payload"}).reason_code,
              "not_compiled");
    EXPECT_EQ(policy.authorize_task_url("", "").reason_code, "invalid_url");
}

TEST(CapabilityQueryTest, EngineAdmissionEnforcesPolicyEvenWithHandlerRegistered) {
    InstanceConfigCapabilities build;
    build.enabled_protocols = {"memory"};
    // 'memory' is compiled in, but disabled by instance policy.
    auto policy = std::make_shared<CapabilityPolicy>(
        build, std::set<std::string>{"protocol:memory"}, false);

    DownloadEngine engine;
    engine.set_capability_policy(policy);
    engine.register_protocol(std::make_unique<DummyTransferProtocol>());
    // A native handler for 'memory' is registered; policy still gates admission.
    const auto decision = engine.query_capability(CapabilityRequest{"", "memory://payload"});
    EXPECT_FALSE(decision.allowed);
    EXPECT_EQ(decision.denied_by, CapabilityLayer::InstancePolicy);

    try {
        (void)engine.add_task("memory://payload");
        FAIL() << "add_task should reject capability-disabled protocol";
    } catch (const CapabilityDeniedException& e) {
        EXPECT_EQ(e.decision().reason_code, "policy_disabled");
        EXPECT_EQ(e.decision().denied_by, CapabilityLayer::InstancePolicy);
    }
    try {
        (void)engine.add_task_as_id(42, "memory://payload", DownloadOptions{});
        FAIL() << "add_task_as_id should reject capability-disabled protocol";
    } catch (const CapabilityDeniedException& e) {
        EXPECT_EQ(e.decision().reason_code, "policy_disabled");
    }
    EXPECT_TRUE(engine.add_tasks({"memory://payload"}).empty());

    // Removing the policy restores handler admission.
    engine.set_capability_policy(nullptr);
    ASSERT_NE(engine.add_task("memory://payload"), nullptr);
}

TEST(CapabilityQueryTest, NetworkPolicyBlocksHostsOutsideAllowlist) {
    InstanceConfigCapabilities build;
    build.enabled_protocols = {"http", "https"};
    falcon::CapabilityNetworkPolicy network;
    network.block_official_network = true;
    network.allowed_hosts = {"127.0.0.1"};
    CapabilityPolicy policy(build, {}, false, network);

    const auto allowed = policy.authorize_task_url("http://127.0.0.1:8080/payload", "");
    EXPECT_TRUE(allowed.allowed);
    const auto blocked = policy.authorize_task_url("https://api.example.com/update", "");
    EXPECT_FALSE(blocked.allowed);
    EXPECT_EQ(blocked.denied_by, CapabilityLayer::InstancePolicy);
    EXPECT_EQ(blocked.reason_code, "official_network_blocked");
    EXPECT_EQ(capability_host("HTTPS://u:p@API.Example.COM/a"), "api.example.com");
}

TEST(CapabilityQueryTest, TaskAuthorizationGrantsCannotElevateDisabledCapabilities) {
    InstanceConfigCapabilities build;
    build.enabled_protocols = {"memory"};
    CapabilityPolicy policy(build, {"protocol:memory"},
                            /*require_task_authorization=*/true);
    EXPECT_EQ(policy.authorize_task_url("memory://payload", "", {"*"}).denied_by,
              CapabilityLayer::InstancePolicy);
    EXPECT_EQ(policy.authorize_task_url("http://payload", "", {}).denied_by,
              CapabilityLayer::Build);
}

TEST(CapabilityQueryTest, BuildGatesMediaAndSqliteAndNormalizesScheme) {
    InstanceConfigCapabilities build;
    build.enabled_protocols = {"http"};
    build.media_enabled = false;
    build.sqlite_persistence = false;
    CapabilityPolicy policy(build, {}, false);

    EXPECT_EQ(policy.build_capabilities().enabled_protocols, build.enabled_protocols);
    EXPECT_FALSE(policy.build_capabilities().media_enabled);
    EXPECT_STREQ(capability_layer_name(static_cast<CapabilityLayer>(999)), "unknown");
    EXPECT_EQ(capability_for_url("@@HTTP://example.com/file"), "protocol:http");

    const auto media = policy.query(CapabilityRequest{"media"});
    EXPECT_FALSE(media.allowed);
    EXPECT_EQ(media.denied_by, CapabilityLayer::Build);
    EXPECT_EQ(media.reason_code, "not_compiled");

    const auto sqlite = policy.query(CapabilityRequest{"persistence.sqlite"});
    EXPECT_FALSE(sqlite.allowed);
    EXPECT_EQ(sqlite.denied_by, CapabilityLayer::Build);
    EXPECT_EQ(sqlite.reason_code, "not_compiled");
}

}  // namespace
}  // namespace falcon
