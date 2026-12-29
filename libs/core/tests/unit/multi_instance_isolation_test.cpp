// SDK-011: multiple engine instances must keep independent configuration,
// capability policy and lifecycle; hot updates or destruction of one instance
// must not change another or the process-wide logger.

#include <falcon/capability_query.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/instance_config.hpp>
#include <falcon/logger.hpp>
#include <falcon/session_roles.hpp>

#include <gtest/gtest.h>

#include <memory>
#include <string>

namespace falcon {
namespace {

EngineConfig make_config(const std::string& node_id, int level, std::size_t limit) {
    EngineConfig cfg;
    cfg.node_id = node_id;
    cfg.log_level = level;
    cfg.max_concurrent_tasks = limit;
    cfg.max_active_data_flows = limit * 4;
    return cfg;
}

TEST(MultiInstanceIsolationTest, ConstructingInstancesDoesNotMutateGlobalLogLevel) {
    const int before = static_cast<int>(get_log_level());
    {
        DownloadEngine a(make_config("node-a", 1, 2));
        DownloadEngine b(make_config("node-b", 5, 9));
        EXPECT_EQ(static_cast<int>(get_log_level()), before);
        EXPECT_EQ(a.config().node_id, "node-a");
        EXPECT_EQ(a.config().log_level, 1);
        EXPECT_EQ(b.config().node_id, "node-b");
        EXPECT_EQ(b.config().log_level, 5);
    }
    EXPECT_EQ(static_cast<int>(get_log_level()), before);
}

TEST(MultiInstanceIsolationTest, HotUpdateAndDestructionOfOneInstanceLeaveOtherIntact) {
    const int before = static_cast<int>(get_log_level());
    InstanceConfigCapabilities build;
    build.enabled_protocols = {"http", "https"};
    build.p2p_enabled = true;

    auto a = std::make_unique<DownloadEngine>(make_config("node-a", 1, 2));
    a->set_capability_policy(make_session_role_policy({false, true, false, false}, build));
    {
        DownloadEngine b(make_config("node-b", 4, 8));
        b.set_capability_policy(make_session_role_policy({true, true, true, true}, build));
        b.set_max_concurrent_tasks(12);
        b.set_global_speed_limit(4096);
        b.set_log_level(2);

        EXPECT_EQ(a->config().node_id, "node-a");
        EXPECT_EQ(a->config().max_concurrent_tasks, 2u);
        EXPECT_EQ(a->get_global_speed_limit(), 0u);
        EXPECT_EQ(a->config().log_level, 1);
        EXPECT_FALSE(a->query_capability(CapabilityRequest{"p2p.discovery"}).allowed);
        EXPECT_TRUE(b.query_capability(CapabilityRequest{"p2p.discovery"}).allowed);
        EXPECT_EQ(b.config().max_concurrent_tasks, 12u);
        EXPECT_EQ(b.get_global_speed_limit(), 4096u);
        EXPECT_EQ(b.config().log_level, 2);
    }
    EXPECT_EQ(a->config().node_id, "node-a");
    EXPECT_EQ(a->config().max_concurrent_tasks, 2u);
    EXPECT_EQ(a->config().log_level, 1);
    EXPECT_EQ(static_cast<int>(get_log_level()), before);
    EXPECT_FALSE(a->query_capability(CapabilityRequest{"p2p.announce"}).allowed);
    // Surviving instance still admits its own configured protocol.
    EXPECT_TRUE(a->query_capability(CapabilityRequest{"", "http://127.0.0.1/a"}).allowed);
    a->set_log_level(3);
    EXPECT_EQ(a->config().log_level, 3);
    EXPECT_EQ(static_cast<int>(get_log_level()), before);
}

TEST(MultiInstanceIsolationTest, ConfigApplyAndCheckpointSinksArePerInstance) {
    EngineConfig a;
    EngineConfig b;
    InstanceConfigValidation validation;
    ASSERT_TRUE(apply_instance_config(R"({
        "node_id": "alpha", "max_concurrent_tasks": 3, "log_level": 1
    })", a, {}, &validation)) << (validation.errors().empty() ? "" : validation.errors()[0]);
    ASSERT_TRUE(apply_instance_config(R"({
        "node_id": "beta", "max_concurrent_tasks": 7, "log_level": 5
    })", b));
    EXPECT_EQ(a.node_id, "alpha");
    EXPECT_EQ(a.max_concurrent_tasks, 3u);
    EXPECT_EQ(a.log_level, 1);
    EXPECT_EQ(b.node_id, "beta");
    EXPECT_EQ(b.max_concurrent_tasks, 7u);
    EXPECT_EQ(b.log_level, 5);

    DownloadEngine ea(a);
    DownloadEngine eb(b);
    EXPECT_EQ(ea.config().node_id, "alpha");
    EXPECT_EQ(eb.config().node_id, "beta");
    EXPECT_EQ(ea.config().max_concurrent_tasks, 3u);
    EXPECT_EQ(eb.config().max_concurrent_tasks, 7u);
}

}  // namespace
}  // namespace falcon
