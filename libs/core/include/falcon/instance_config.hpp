#pragma once

#include "download_options.hpp"

#include <set>
#include <string>
#include <vector>

namespace falcon {

/// One structured diagnostic emitted while validating an instance configuration.
struct ConfigDiagnostic {
    enum class Severity { Error, Warning };

    Severity severity = Severity::Error;
    /// Stable machine-readable code: invalid_json, unknown_field, invalid_value,
    /// conflict, missing_dependency.
    std::string code;
    /// JSON path of the offending field, e.g. "/network/max_data_flows_per_task".
    std::string path;
    std::string message;
};

struct InstanceConfigValidation {
    std::vector<ConfigDiagnostic> diagnostics;

    [[nodiscard]] bool ok() const noexcept;
    [[nodiscard]] std::vector<std::string> errors() const;
};

/// Build-time capabilities of the SDK binary hosting the instance.
/// The validator rejects configuration that requests a capability that was
/// compiled out instead of silently ignoring the field.
struct InstanceConfigCapabilities {
    std::set<std::string> enabled_protocols{"http", "https"};
    bool sqlite_persistence = true;
    bool p2p_enabled = false;
    bool media_enabled = false;
};

/// Validate a JSON instance configuration against the schema and build capabilities.
/// Unknown fields, conflicting values and missing dependencies are all reported
/// as structured diagnostics; additive-only future fields are rejected until
/// the schema is extended so typos cannot be silently ignored.
[[nodiscard]] InstanceConfigValidation validate_instance_config(
    const std::string& json_text,
    const InstanceConfigCapabilities& capabilities = {});

/// Validate and apply an instance configuration to an EngineConfig.
/// On any error `out` is left unchanged and diagnostics are written to `result`
/// when provided.
bool apply_instance_config(const std::string& json_text,
                           EngineConfig& out,
                           const InstanceConfigCapabilities& capabilities = {},
                           InstanceConfigValidation* result = nullptr);

}  // namespace falcon
