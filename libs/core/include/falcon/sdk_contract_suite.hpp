/**
 * @file sdk_contract_suite.hpp
 * @brief MOB-017 shared cross-platform SDK contract cases and result matrix
 *
 * Defines backend-neutral contract cases (create without start, cancel before
 * start, checkpoint resume, stale events, authorization failure, callback
 * destruction, resource release) and a strict result matrix that distinguishes
 * Pass / Unsupported / Untested / Failed. Passing a case requires real adapter
 * evidence; platforms without executed results stay Untested.
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace falcon {

enum class ContractStatus { Pass, Unsupported, Untested, Failed };
enum class ContractPlatform { DesktopWindows, Android, Ios, HarmonyOs };

std::string contract_status_name(ContractStatus status);
std::string contract_platform_name(ContractPlatform platform);

struct ContractCase {
    std::string id;
    std::string title;
    std::string required_capability;
};

const std::vector<ContractCase>& sdk_contract_cases();

struct ContractResult {
    ContractPlatform platform = ContractPlatform::DesktopWindows;
    std::string case_id;
    ContractStatus status = ContractStatus::Untested;
    std::string reason_code;
    std::string evidence;
};

class SdkContractMatrix {
public:
    bool record(const ContractResult& result, std::string& error);
    [[nodiscard]] const std::vector<ContractResult>& results() const noexcept {
        return results_;
    }
    [[nodiscard]] std::string export_json() const;
    [[nodiscard]] std::size_t pass_count(ContractPlatform platform) const;
    [[nodiscard]] std::size_t untested_count(ContractPlatform platform) const;

private:
    std::vector<ContractResult> results_;
};

/// Validate a serialized contract matrix document (no Pass without evidence,
/// no unknown case IDs, no duplicate platform/case pairs).
bool validate_sdk_contract_json(const std::string& json_text,
                                std::string& error);

} // namespace falcon
