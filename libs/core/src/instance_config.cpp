#include "falcon/instance_config.hpp"

#ifdef FALCON_USE_NLOHMANN_JSON
#include <nlohmann/json.hpp>
#endif

#include <algorithm>
#include <cstdint>
#include <limits>

namespace falcon {

namespace {

using Diagnostic = ConfigDiagnostic;
using Severity = ConfigDiagnostic::Severity;

void add_error(std::vector<Diagnostic>& out, const std::string& code,
               const std::string& path, const std::string& message) {
    out.push_back(Diagnostic{Severity::Error, code, path, message});
}

void add_warning(std::vector<Diagnostic>& out, const std::string& code,
                 const std::string& path, const std::string& message) {
    out.push_back(Diagnostic{Severity::Warning, code, path, message});
}

std::string join_path(const std::string& base, const std::string& key) {
    return base + "/" + key;
}

#ifdef FALCON_USE_NLOHMANN_JSON
using Json = nlohmann::json;

void check_unknown(const Json& obj, const std::vector<std::string>& allowed,
                   const std::string& path, std::vector<Diagnostic>& diags) {
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        const std::string& key = it.key();
        if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) {
            add_error(diags, "unknown_field", join_path(path, key),
                      "unknown instance configuration field '" + key + "'");
        }
    }
}

template <typename T>
void read_uint(const Json& obj, const std::string& key, const std::string& path,
               T default_value, T min_value, T max_value,
               std::vector<Diagnostic>& diags, T& out) {
    out = default_value;
    auto it = obj.find(key);
    if (it == obj.end()) return;
    const std::string full = join_path(path, key);
    if (!it->is_number_unsigned() && !it->is_number_integer()) {
        add_error(diags, "invalid_value", full,
                  "'" + key + "' must be an unsigned integer");
        return;
    }
    const std::int64_t signed_value = it->get<std::int64_t>();
    if (signed_value < 0) {
        add_error(diags, "invalid_value", full,
                  "'" + key + "' must not be negative");
        return;
    }
    const auto value = static_cast<std::uint64_t>(signed_value);
    if (value < static_cast<std::uint64_t>(min_value) ||
        value > static_cast<std::uint64_t>(max_value)) {
        add_error(diags, "invalid_value", full,
                  "'" + key + "' must be within [" + std::to_string(min_value) +
                      ", " + std::to_string(max_value) + "]");
        return;
    }
    out = static_cast<T>(value);
}

void read_bool(const Json& obj, const std::string& key, const std::string& path,
               bool default_value, std::vector<Diagnostic>& diags, bool& out) {
    out = default_value;
    auto it = obj.find(key);
    if (it == obj.end()) return;
    const std::string full = join_path(path, key);
    if (!it->is_boolean()) {
        add_error(diags, "invalid_value", full, "'" + key + "' must be a boolean");
        return;
    }
    out = it->get<bool>();
}

void read_string(const Json& obj, const std::string& key, const std::string& path,
                 const std::string& default_value, std::vector<Diagnostic>& diags,
                 std::string& out) {
    out = default_value;
    auto it = obj.find(key);
    if (it == obj.end()) return;
    const std::string full = join_path(path, key);
    if (!it->is_string()) {
        add_error(diags, "invalid_value", full, "'" + key + "' must be a string");
        return;
    }
    out = it->get<std::string>();
}

struct ParsedConfig {
    std::string node_id;
    std::size_t max_concurrent_tasks = 5;
    std::size_t max_active_data_flows = 64;
    std::size_t max_data_flows_per_task = 8;
    std::size_t max_data_flows_per_host = 16;
    std::size_t max_buffered_write_bytes = 64u * 1024u * 1024u;
    std::size_t write_buffer_low_watermark = 48u * 1024u * 1024u;
    std::size_t global_speed_limit = 0;
    std::size_t global_speed_burst = 1024u * 1024u;
    int log_level = 3;
    std::set<std::string> enabled_protocols;
};

InstanceConfigValidation validate_and_parse(
    const std::string& json_text, const InstanceConfigCapabilities& capabilities,
    ParsedConfig& parsed) {
    InstanceConfigValidation result;
    Json root = Json::parse(json_text, nullptr, false);
    if (root.is_discarded()) {
        add_error(result.diagnostics, "invalid_json", "",
                  "instance configuration is not valid JSON");
        return result;
    }
    if (!root.is_object()) {
        add_error(result.diagnostics, "invalid_value", "",
                  "instance configuration root must be an object");
        return result;
    }
    check_unknown(root,
                  {"node_id", "max_concurrent_tasks", "max_active_data_flows",
                   "max_data_flows_per_task", "max_data_flows_per_host",
                   "max_buffered_write_bytes", "write_buffer_low_watermark",
                   "global_speed_limit", "global_speed_burst", "log_level",
                   "enabled_protocols", "persistence", "network", "p2p", "media"},
                  "", result.diagnostics);

    read_string(root, "node_id", "", "", result.diagnostics, parsed.node_id);
    read_uint(root, "max_concurrent_tasks", "", std::size_t{5}, std::size_t{1},
              std::size_t{4096}, result.diagnostics, parsed.max_concurrent_tasks);
    read_uint(root, "max_active_data_flows", "", std::size_t{64}, std::size_t{1},
              std::size_t{65536}, result.diagnostics, parsed.max_active_data_flows);
    read_uint(root, "max_data_flows_per_task", "", std::size_t{8}, std::size_t{1},
              std::size_t{65536}, result.diagnostics, parsed.max_data_flows_per_task);
    read_uint(root, "max_data_flows_per_host", "", std::size_t{16}, std::size_t{1},
              std::size_t{65536}, result.diagnostics, parsed.max_data_flows_per_host);
    read_uint(root, "max_buffered_write_bytes", "", std::size_t{64u * 1024u * 1024u},
              std::size_t{1}, std::numeric_limits<std::size_t>::max(),
              result.diagnostics, parsed.max_buffered_write_bytes);
    read_uint(root, "write_buffer_low_watermark", "",
              std::size_t{48u * 1024u * 1024u}, std::size_t{1},
              std::numeric_limits<std::size_t>::max(), result.diagnostics,
              parsed.write_buffer_low_watermark);
    read_uint(root, "global_speed_limit", "", std::size_t{0}, std::size_t{0},
              std::numeric_limits<std::size_t>::max(), result.diagnostics,
              parsed.global_speed_limit);
    read_uint(root, "global_speed_burst", "", std::size_t{1024u * 1024u},
              std::size_t{1}, std::numeric_limits<std::size_t>::max(),
              result.diagnostics, parsed.global_speed_burst);
    std::size_t level_raw = 3;
    read_uint(root, "log_level", "", std::size_t{3}, std::size_t{0}, std::size_t{5},
              result.diagnostics, level_raw);
    parsed.log_level = static_cast<int>(level_raw);

    parsed.enabled_protocols = capabilities.enabled_protocols;
    if (auto it = root.find("enabled_protocols"); it != root.end()) {
        if (!it->is_array()) {
            add_error(result.diagnostics, "invalid_value", "/enabled_protocols",
                      "'enabled_protocols' must be an array of strings");
        } else {
            parsed.enabled_protocols.clear();
            for (std::size_t i = 0; i < it->size(); ++i) {
                const std::string path = "/enabled_protocols/" + std::to_string(i);
                if (!(*it)[i].is_string()) {
                    add_error(result.diagnostics, "invalid_value", path,
                              "protocol name must be a string");
                    continue;
                }
                const std::string protocol = (*it)[i].get<std::string>();
                if (capabilities.enabled_protocols.count(protocol) == 0) {
                    add_error(result.diagnostics, "missing_dependency", path,
                              "protocol '" + protocol +
                                  "' is not compiled into this SDK build");
                } else {
                    parsed.enabled_protocols.insert(protocol);
                }
            }
        }
    }

    std::string persistence_path;
    if (auto it = root.find("persistence"); it != root.end()) {
        const std::string path = "/persistence";
        if (!it->is_object()) {
            add_error(result.diagnostics, "invalid_value", path,
                      "'persistence' must be an object");
        } else {
            check_unknown(*it, {"mode", "path"}, path, result.diagnostics);
            std::string mode = "memory";
            read_string(*it, "mode", path, "memory", result.diagnostics, mode);
            read_string(*it, "path", path, "", result.diagnostics, persistence_path);
            if (mode == "sqlite") {
                if (!capabilities.sqlite_persistence) {
                    add_error(result.diagnostics, "missing_dependency",
                              join_path(path, "mode"),
                              "SQLite persistence is not compiled into this SDK build");
                }
                if (persistence_path.empty()) {
                    add_error(result.diagnostics, "missing_dependency",
                              join_path(path, "path"),
                              "SQLite persistence requires a non-empty 'path'");
                }
            } else if (mode != "memory") {
                add_error(result.diagnostics, "invalid_value",
                          join_path(path, "mode"),
                          "'mode' must be 'memory' or 'sqlite'");
            }
        }
    }

    bool network_allow_lan = false;
    if (auto it = root.find("network"); it != root.end()) {
        const std::string path = "/network";
        if (!it->is_object()) {
            add_error(result.diagnostics, "invalid_value", path,
                      "'network' must be an object");
        } else {
            check_unknown(*it, {"disable_official_network", "allow_lan"}, path,
                          result.diagnostics);
            bool disable_official_network = false;
            read_bool(*it, "disable_official_network", path, false,
                      result.diagnostics, disable_official_network);
            read_bool(*it, "allow_lan", path, false, result.diagnostics,
                      network_allow_lan);
        }
    }

    bool p2p_enabled = false;
    if (auto it = root.find("p2p"); it != root.end()) {
        const std::string path = "/p2p";
        if (!it->is_object()) {
            add_error(result.diagnostics, "invalid_value", path,
                      "'p2p' must be an object");
        } else {
            check_unknown(*it, {"enabled", "discovery", "announce", "upload"},
                          path, result.diagnostics);
            bool discovery = false, announce = false, upload = false;
            read_bool(*it, "enabled", path, false, result.diagnostics, p2p_enabled);
            read_bool(*it, "discovery", path, false, result.diagnostics, discovery);
            read_bool(*it, "announce", path, false, result.diagnostics, announce);
            read_bool(*it, "upload", path, false, result.diagnostics, upload);
            if (!p2p_enabled && (discovery || announce || upload)) {
                add_error(result.diagnostics, "conflict", path,
                          "'discovery'/'announce'/'upload' require 'p2p.enabled'");
            }
            if (p2p_enabled && !capabilities.p2p_enabled) {
                add_error(result.diagnostics, "missing_dependency",
                          join_path(path, "enabled"),
                          "P2P networking is not compiled into this SDK build");
            }
            if (p2p_enabled && parsed.node_id.empty()) {
                add_error(result.diagnostics, "missing_dependency", "/node_id",
                          "P2P networking requires an explicit 'node_id'");
            }
        }
    }
    if (network_allow_lan && (!p2p_enabled || !capabilities.p2p_enabled)) {
        add_error(result.diagnostics, "missing_dependency",
                  "/network/allow_lan",
                  "LAN operation requires P2P support and 'p2p.enabled'");
    }

    if (auto it = root.find("media"); it != root.end()) {
        const std::string path = "/media";
        if (!it->is_object()) {
            add_error(result.diagnostics, "invalid_value", path,
                      "'media' must be an object");
        } else {
            check_unknown(*it, {"enabled"}, path, result.diagnostics);
            bool media_enabled = false;
            read_bool(*it, "enabled", path, false, result.diagnostics, media_enabled);
            if (media_enabled && !capabilities.media_enabled) {
                add_error(result.diagnostics, "missing_dependency",
                          join_path(path, "enabled"),
                          "media playback support is not compiled into this SDK build");
            }
        }
    }

    // Cross-field conflicts.
    if (parsed.max_data_flows_per_task > parsed.max_active_data_flows) {
        add_error(result.diagnostics, "conflict", "/max_data_flows_per_task",
                  "'max_data_flows_per_task' exceeds 'max_active_data_flows'");
    }
    if (parsed.max_data_flows_per_host > parsed.max_active_data_flows) {
        add_error(result.diagnostics, "conflict", "/max_data_flows_per_host",
                  "'max_data_flows_per_host' exceeds 'max_active_data_flows'");
    }
    if (parsed.write_buffer_low_watermark > parsed.max_buffered_write_bytes) {
        add_error(result.diagnostics, "conflict", "/write_buffer_low_watermark",
                  "'write_buffer_low_watermark' exceeds 'max_buffered_write_bytes'");
    }
    if (parsed.global_speed_limit > 0 &&
        parsed.global_speed_burst > parsed.global_speed_limit * 60) {
        add_warning(result.diagnostics, "burst_very_large", "/global_speed_burst",
                    "burst exceeds 60 seconds of the global speed limit");
    }
    return result;
}
#endif

}  // namespace

bool InstanceConfigValidation::ok() const noexcept {
    return std::none_of(diagnostics.begin(), diagnostics.end(),
                        [](const Diagnostic& d) {
                            return d.severity == Severity::Error;
                        });
}

std::vector<std::string> InstanceConfigValidation::errors() const {
    std::vector<std::string> out;
    for (const auto& d : diagnostics) {
        if (d.severity == Severity::Error) {
            out.push_back(d.code + "@" + d.path + ": " + d.message);
        }
    }
    return out;
}  // GCOVR_EXCL_LINE

InstanceConfigValidation validate_instance_config(
    const std::string& json_text, const InstanceConfigCapabilities& capabilities) {
    ParsedConfig parsed;
    return validate_and_parse(json_text, capabilities, parsed);
}

bool apply_instance_config(const std::string& json_text, EngineConfig& out,
                           const InstanceConfigCapabilities& capabilities,
                           InstanceConfigValidation* result) {
#ifdef FALCON_USE_NLOHMANN_JSON
    ParsedConfig parsed;
    InstanceConfigValidation validation =
        validate_and_parse(json_text, capabilities, parsed);
    if (result) *result = validation;
    if (!validation.ok()) return false;
    Json root = Json::parse(json_text, nullptr, false);
    if (!root.is_object()) return false;
    if (root.contains("node_id") && !parsed.node_id.empty()) {
        out.node_id = parsed.node_id;
    }
    out.max_concurrent_tasks = parsed.max_concurrent_tasks;
    out.max_active_data_flows = parsed.max_active_data_flows;
    out.max_data_flows_per_task = parsed.max_data_flows_per_task;
    out.max_data_flows_per_host = parsed.max_data_flows_per_host;
    out.max_buffered_write_bytes = parsed.max_buffered_write_bytes;
    out.write_buffer_low_watermark = parsed.write_buffer_low_watermark;
    out.global_speed_limit = parsed.global_speed_limit;
    out.global_speed_burst = parsed.global_speed_burst;
    out.log_level = parsed.log_level;
    return true;
#else
    InstanceConfigValidation validation;
    add_error(validation.diagnostics, "missing_dependency", "",
              "JSON instance configuration requires nlohmann_json at build time");
    if (result) *result = validation;
    return false;
#endif
}

}  // namespace falcon
