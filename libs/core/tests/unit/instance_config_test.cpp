// SDK-004: instance configuration diagnostics for unknown fields, conflicts
// and missing build/runtime dependencies, plus safe application to EngineConfig.

#include <falcon/instance_config.hpp>

#include <gtest/gtest.h>

#include <string>

namespace {

using falcon::ConfigDiagnostic;
using falcon::EngineConfig;
using falcon::InstanceConfigCapabilities;
using falcon::apply_instance_config;
using falcon::validate_instance_config;

bool has_code(const falcon::InstanceConfigValidation& v,
              const std::string& code, const std::string& path = "") {
    for (const auto& d : v.diagnostics) {
        if (d.code == code &&
            (path.empty() || d.path == path) &&
            d.severity == ConfigDiagnostic::Severity::Error) {
            return true;
        }
    }
    return false;
}

InstanceConfigCapabilities lite_capabilities() {
    InstanceConfigCapabilities caps;
    caps.enabled_protocols = {"http", "https"};
    caps.sqlite_persistence = false;
    caps.p2p_enabled = false;
    caps.media_enabled = false;
    return caps;
}

TEST(InstanceConfigTest, EmptyAndValidConfigAppliesToEngineConfig) {
    EXPECT_TRUE(validate_instance_config("{}", lite_capabilities()).ok());

    EngineConfig cfg;
    const std::string json = R"({
        "node_id": "sdk-instance-1",
        "max_concurrent_tasks": 3,
        "max_active_data_flows": 12,
        "max_data_flows_per_task": 4,
        "max_data_flows_per_host": 6,
        "max_buffered_write_bytes": 1048576,
        "write_buffer_low_watermark": 524288,
        "global_speed_limit": 2048,
        "global_speed_burst": 4096,
        "log_level": 2,
        "enabled_protocols": ["http", "https"],
        "persistence": {"mode": "memory"},
        "network": {"disable_official_network": true, "allow_lan": false}
    })";
    falcon::InstanceConfigValidation validation;
    ASSERT_TRUE(apply_instance_config(json, cfg, lite_capabilities(), &validation))
        << (validation.errors().empty() ? "" : validation.errors()[0]);
    EXPECT_EQ(cfg.node_id, "sdk-instance-1");
    EXPECT_EQ(cfg.max_concurrent_tasks, 3u);
    EXPECT_EQ(cfg.max_active_data_flows, 12u);
    EXPECT_EQ(cfg.max_data_flows_per_task, 4u);
    EXPECT_EQ(cfg.max_data_flows_per_host, 6u);
    EXPECT_EQ(cfg.max_buffered_write_bytes, 1048576u);
    EXPECT_EQ(cfg.write_buffer_low_watermark, 524288u);
    EXPECT_EQ(cfg.global_speed_limit, 2048u);
    EXPECT_EQ(cfg.global_speed_burst, 4096u);
    EXPECT_EQ(cfg.log_level, 2);
}

TEST(InstanceConfigTest, UnknownFieldsReportStructuredPaths) {
    const auto v = validate_instance_config(R"({
        "max_concurent_tasks": 3,
        "persistence": {"mode": "memory", "tiltl": 7},
        "network": {"allow_lan_t": true}
    })", lite_capabilities());
    EXPECT_FALSE(v.ok());
    EXPECT_TRUE(has_code(v, "unknown_field", "/max_concurent_tasks"));
    EXPECT_TRUE(has_code(v, "unknown_field", "/persistence/tiltl"));
    EXPECT_TRUE(has_code(v, "unknown_field", "/network/allow_lan_t"));
}

TEST(InstanceConfigTest, ConflictingBudgetsAndFlagsAreDiagnosed) {
    const auto v = validate_instance_config(R"({
        "max_active_data_flows": 4,
        "max_data_flows_per_task": 8,
        "max_data_flows_per_host": 9,
        "max_buffered_write_bytes": 1024,
        "write_buffer_low_watermark": 2048,
        "p2p": {"enabled": false, "announce": true}
    })", lite_capabilities());
    EXPECT_FALSE(v.ok());
    EXPECT_TRUE(has_code(v, "conflict", "/max_data_flows_per_task"));
    EXPECT_TRUE(has_code(v, "conflict", "/max_data_flows_per_host"));
    EXPECT_TRUE(has_code(v, "conflict", "/write_buffer_low_watermark"));
    EXPECT_TRUE(has_code(v, "conflict", "/p2p"));
}

TEST(InstanceConfigTest, MissingDependenciesAreDiagnosed) {
    const auto v = validate_instance_config(R"({
        "enabled_protocols": ["http", "ftp"],
        "persistence": {"mode": "sqlite", "path": ""},
        "network": {"allow_lan": true},
        "p2p": {"enabled": true},
        "media": {"enabled": true}
    })", lite_capabilities());
    EXPECT_FALSE(v.ok());
    EXPECT_TRUE(has_code(v, "missing_dependency", "/enabled_protocols/1"));
    EXPECT_TRUE(has_code(v, "missing_dependency", "/persistence/mode"));
    EXPECT_TRUE(has_code(v, "missing_dependency", "/persistence/path"));
    EXPECT_TRUE(has_code(v, "missing_dependency", "/network/allow_lan"));
    EXPECT_TRUE(has_code(v, "missing_dependency", "/p2p/enabled"));
    EXPECT_TRUE(has_code(v, "missing_dependency", "/node_id"));
    EXPECT_TRUE(has_code(v, "missing_dependency", "/media/enabled"));
}

TEST(InstanceConfigTest, CapabilityEnabledP2PRequiresExplicitNodeId) {
    InstanceConfigCapabilities caps = lite_capabilities();
    caps.p2p_enabled = true;
    caps.media_enabled = true;
    caps.sqlite_persistence = true;
    const std::string valid = R"({
        "node_id": "peer-1",
        "persistence": {"mode": "sqlite", "path": "state.db"},
        "p2p": {"enabled": true, "discovery": true, "announce": false},
        "media": {"enabled": true}
    })";
    EXPECT_TRUE(validate_instance_config(valid, caps).ok());
    const auto v = validate_instance_config(R"({"p2p": {"enabled": true}})", caps);
    EXPECT_FALSE(v.ok());
    EXPECT_TRUE(has_code(v, "missing_dependency", "/node_id"));
}

TEST(InstanceConfigTest, InvalidJsonAndValuesDoNotMutateEngineConfig) {
    EngineConfig cfg;
    cfg.max_concurrent_tasks = 7;
    const falcon::InstanceConfigValidation bad_json =
        validate_instance_config("{not json", lite_capabilities());
    EXPECT_FALSE(bad_json.ok());
    EXPECT_TRUE(has_code(bad_json, "invalid_json"));

    const std::string bad_value = R"({
        "max_concurrent_tasks": -3,
        "log_level": 99,
        "network": {"allow_lan": "yes"},
        "persistence": {"mode": "unknown"}
    })";
    falcon::InstanceConfigValidation validation;
    EXPECT_FALSE(apply_instance_config(bad_value, cfg, lite_capabilities(),
                                       &validation));
    EXPECT_EQ(cfg.max_concurrent_tasks, 7u);
    EXPECT_TRUE(has_code(validation, "invalid_value", "/max_concurrent_tasks"));
    EXPECT_TRUE(has_code(validation, "invalid_value", "/log_level"));
    EXPECT_TRUE(has_code(validation, "invalid_value", "/network/allow_lan"));
    EXPECT_TRUE(has_code(validation, "invalid_value", "/persistence/mode"));
    EXPECT_FALSE(validation.errors().empty());
}

TEST(InstanceConfigTest, RejectsMalformedSectionTypesAndWarnsOnLargeBurst) {
    const auto non_object = validate_instance_config("[1, 2, 3]", lite_capabilities());
    EXPECT_FALSE(non_object.ok());
    EXPECT_TRUE(has_code(non_object, "invalid_value"));

    const auto v = validate_instance_config(R"({
        "max_concurrent_tasks": "three",
        "node_id": 17,
        "enabled_protocols": "http",
        "persistence": 5,
        "network": [],
        "p2p": "off",
        "media": null,
        "global_speed_limit": 10,
        "global_speed_burst": 100000
    })", lite_capabilities());
    EXPECT_FALSE(v.ok());
    EXPECT_TRUE(has_code(v, "invalid_value", "/max_concurrent_tasks"));
    EXPECT_TRUE(has_code(v, "invalid_value", "/node_id"));
    EXPECT_TRUE(has_code(v, "invalid_value", "/enabled_protocols"));
    EXPECT_TRUE(has_code(v, "invalid_value", "/persistence"));
    EXPECT_TRUE(has_code(v, "invalid_value", "/network"));
    EXPECT_TRUE(has_code(v, "invalid_value", "/p2p"));
    EXPECT_TRUE(has_code(v, "invalid_value", "/media"));

    bool warned = false;
    for (const auto& d : v.diagnostics) {
        if (d.code == "burst_very_large" &&
            d.severity == ConfigDiagnostic::Severity::Warning &&
            d.path == "/global_speed_burst") {
            warned = true;
        }
    }
    EXPECT_TRUE(warned);

    const auto bad_protocol = validate_instance_config(
        R"({"enabled_protocols": [42, "http"]})", lite_capabilities());
    EXPECT_TRUE(has_code(bad_protocol, "invalid_value", "/enabled_protocols/0"));
}

}  // namespace
