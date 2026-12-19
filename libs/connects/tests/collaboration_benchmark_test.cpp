// DLC-094：协作收益与降级评估。
// 两台设备（目标端 + 助手）以固定速率模型比较本机、共享出口、独立出口和
// 助手中途失效四条路径，记录目标端有效吞吐与回传开销。
#include <falcon/connects/delegation.hpp>
#include <falcon/connects/fetch_recovery.hpp>
#include <falcon/connects/fetch_result.hpp>
#include <falcon/connects/identity.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace connects = falcon::connects;

namespace {

constexpr std::uint64_t kPayloadBytes = 8 * 1024 * 1024;
constexpr std::uint64_t kOriginRateBytesPerSecond = 16 * 1024 * 1024;
constexpr std::uint64_t kReturnChannelRateBytesPerSecond = 64 * 1024 * 1024;
constexpr std::uint64_t kChunkBytes = 64 * 1024;
constexpr std::uint64_t kLeaseMetadataBytes = 128;
constexpr std::uint64_t kChunkHeaderBytes = 32;
constexpr const char* kScopeFingerprint = "collaboration-assessment";

enum class ScenarioKind {
    kLocalOnly,
    kSharedEgress,
    kIndependentEgress,
    kAssistantOffline,
};

struct ScenarioConfig {
    std::string name;
    std::string egress;
    ScenarioKind kind;
};

struct ScenarioResult {
    std::string scenario;
    std::string egress;
    std::uint64_t payload_bytes = 0;
    std::uint64_t local_bytes = 0;
    std::uint64_t assistant_fetch_bytes = 0;
    std::uint64_t returned_payload_bytes = 0;
    std::uint64_t overhead_bytes = 0;
    std::uint64_t return_bytes = 0;
    std::uint64_t chunks = 0;
    double fetch_seconds = 0.0;
    double return_seconds = 0.0;
    double total_seconds = 0.0;
    double effective_throughput = 0.0;
    bool completed = false;
    std::string error;
};

bool env_truthy(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && std::string(value) == "1";
}

connects::DeviceIdentity make_identity() {
    connects::IdentityLoadResult loaded;
    connects::load_or_create_identity("", loaded);
    return loaded.identity;
}

std::vector<std::uint8_t> make_payload() {
    std::vector<std::uint8_t> payload(kPayloadBytes);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::uint8_t>((i * 31 + 17) % 251);
    }
    return payload;
}

std::vector<std::uint8_t> slice(const std::vector<std::uint8_t>& source,
                                std::uint64_t offset,
                                std::uint64_t length) {
    const auto begin = source.begin() + static_cast<std::ptrdiff_t>(offset);
    return std::vector<std::uint8_t>(begin,
                                     begin + static_cast<std::ptrdiff_t>(length));
}

ScenarioResult run_scenario(const ScenarioConfig& config,
                            const std::vector<std::uint8_t>& payload) {
    ScenarioResult result;
    result.scenario = config.name;
    result.egress = config.egress;
    result.payload_bytes = payload.size();

    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    connects::PermissionRecord grant;
    if (!permissions.grant(ids[0].public_key, ids[1].public_key,
                           connects::Capability::kFileTransfer, grant)) {
        result.error = "目标端未向助手授予文件传输能力";
        return result;
    }

    connects::FetchProgressLedger ledger;
    std::vector<std::uint8_t> output(payload.size(), 0);
    const auto persist = [&](std::uint64_t offset,
                             const std::vector<std::uint8_t>& bytes) {
        if (offset > output.size()
            || bytes.size() > output.size() - static_cast<std::size_t>(offset)) {
            return false;
        }
        std::copy(bytes.begin(), bytes.end(),
                  output.begin() + static_cast<std::ptrdiff_t>(offset));
        return ledger.mark_persisted(kScopeFingerprint, offset, bytes.size());
    };

    const std::uint64_t local_half = payload.size() / 2;
    const std::uint64_t delegated_offset = local_half;
    const std::uint64_t delegated_length = payload.size() - delegated_offset;

    if (!persist(0, slice(payload, 0, local_half))) {
        result.error = "目标端本机区间未能持久化";
        return result;
    }
    result.local_bytes += local_half;

    if (config.kind == ScenarioKind::kLocalOnly) {
        if (!persist(delegated_offset,
                     slice(payload, delegated_offset, delegated_length))) {
            result.error = "本机独立完成路径未能持久化剩余区间";
            return result;
        }
        result.local_bytes += delegated_length;
    } else {
        connects::DelegatedFetchAuthority authority(permissions);
        connects::FetchLease lease;
        if (authority.claim(ids[0].public_key, ids[1].public_key,
                            {kScopeFingerprint, delegated_offset,
                             delegated_length},
                            lease)
            != connects::ClaimStatus::kOk) {
            result.error = "助手领取代取租约失败";
            return result;
        }

        result.overhead_bytes += kLeaseMetadataBytes;
        connects::DelegatedFetchResultCommitter committer(
            authority, persist, persist);

        const std::uint64_t assistant_length =
            config.kind == ScenarioKind::kAssistantOffline
                ? delegated_length / 2
                : delegated_length;
        for (std::uint64_t offset = delegated_offset;
             offset < delegated_offset + assistant_length;
             offset += kChunkBytes) {
            const auto length = std::min<std::uint64_t>(
                kChunkBytes, delegated_offset + assistant_length - offset);
            const auto status = committer.submit_lease(
                lease, ids[1].public_key, offset, slice(payload, offset, length));
            if (status != connects::SubmitStatus::kOk) {
                result.error = "助手片段提交失败: "
                               + std::to_string(static_cast<int>(status));
                return result;
            }
            result.returned_payload_bytes += length;
            result.assistant_fetch_bytes += length;
            result.overhead_bytes += kChunkHeaderBytes;
            ++result.chunks;
        }

        if (config.kind == ScenarioKind::kAssistantOffline) {
            const auto missing = ledger.missing_ranges(
                kScopeFingerprint, delegated_offset, delegated_length);
            if (missing.empty()) {
                result.error = "助手失效后未识别出未持久化区间";
                return result;
            }
            for (const auto& range : missing) {
                if (!persist(range.offset,
                             slice(payload, range.offset, range.length))) {
                    result.error = "本机补取未持久化区间失败";
                    return result;
                }
                result.local_bytes += range.length;
            }
        }
    }

    if (output != payload) {
        result.error = "目标端最终字节与源不一致";
        return result;
    }
    if (!ledger.missing_ranges(kScopeFingerprint, 0, payload.size()).empty()) {
        result.error = "目标端仍存在未持久化区间";
        return result;
    }

    result.return_bytes = result.returned_payload_bytes + result.overhead_bytes;
    switch (config.kind) {
        case ScenarioKind::kLocalOnly:
            result.fetch_seconds = static_cast<double>(payload.size())
                                   / kOriginRateBytesPerSecond;
            break;
        case ScenarioKind::kSharedEgress:
            result.fetch_seconds = static_cast<double>(
                                       result.local_bytes
                                       + result.assistant_fetch_bytes)
                                   / kOriginRateBytesPerSecond;
            break;
        case ScenarioKind::kIndependentEgress:
            result.fetch_seconds = std::max(
                                       static_cast<double>(result.local_bytes),
                                       static_cast<double>(
                                           result.assistant_fetch_bytes))
                                   / kOriginRateBytesPerSecond;
            break;
        case ScenarioKind::kAssistantOffline: {
            const auto staged = std::max(
                static_cast<double>(local_half),
                static_cast<double>(result.assistant_fetch_bytes));
            const auto remaining =
                static_cast<double>(result.local_bytes - local_half);
            result.fetch_seconds = staged / kOriginRateBytesPerSecond
                                   + remaining / kOriginRateBytesPerSecond;
            break;
        }
    }
    result.return_seconds = static_cast<double>(result.return_bytes)
                            / kReturnChannelRateBytesPerSecond;
    result.total_seconds = result.fetch_seconds + result.return_seconds;
    result.effective_throughput = static_cast<double>(payload.size())
                                  / result.total_seconds;
    result.completed = true;
    return result;
}

void write_report(const std::vector<ScenarioResult>& results) {
    const auto report = std::filesystem::current_path()
                        / "docs" / "performance"
                        / "delegated-fetch-assessment-2026-12.csv";
    std::filesystem::create_directories(report.parent_path());
    std::ofstream output(report, std::ios::trunc);
    if (!output.is_open()) {
        ADD_FAILURE() << "cannot write assessment artifact: " << report.string();
        return;
    }
    output << "scenario,egress,payload_bytes,local_fetch_bytes,assistant_fetch_bytes,"
              "returned_payload_bytes,return_overhead_bytes,return_bytes,chunks,"
              "fetch_seconds,return_seconds,total_seconds,"
              "effective_throughput_bytes_per_second,completed\n";
    output << std::fixed << std::setprecision(6);
    for (const auto& row : results) {
        output << row.scenario << ',' << row.egress << ',' << row.payload_bytes
               << ',' << row.local_bytes << ',' << row.assistant_fetch_bytes
               << ',' << row.returned_payload_bytes << ',' << row.overhead_bytes
               << ',' << row.return_bytes << ',' << row.chunks << ','
               << row.fetch_seconds << ',' << row.return_seconds << ','
               << row.total_seconds << ',' << row.effective_throughput << ','
               << (row.completed ? "true" : "false") << '\n';
    }
    output.close();
    std::cout << "Delegated fetch assessment saved to " << report.string() << '\n';
    for (const auto& row : results) {
        std::cout << "  " << row.scenario << ": "
                  << row.effective_throughput / (1024.0 * 1024.0)
                  << " MiB/s, overhead=" << row.overhead_bytes << " B\n";
    }
}

}  // namespace

TEST(ConnectsCollaborationTest, AssistantFailureCompletesLocallyFromLedger) {
    const auto payload = make_payload();
    const ScenarioResult result = run_scenario(
        {"assistant_offline", "independent+failover",
         ScenarioKind::kAssistantOffline},
        payload);
    ASSERT_TRUE(result.completed) << result.error;
    EXPECT_LT(result.assistant_fetch_bytes, result.payload_bytes / 2);
    EXPECT_GT(result.local_bytes, result.payload_bytes / 2);
    EXPECT_GT(result.overhead_bytes, 0U);
    EXPECT_GT(result.effective_throughput, 0.0);
}

TEST(ConnectsCollaborationBenchmarkTest,
     RecordsSharedIndependentAndAssistantOfflineScenarios) {
    if (!env_truthy("FALCON_RUN_COLLABORATION_BENCHMARK")) {
        GTEST_SKIP()
            << "Set FALCON_RUN_COLLABORATION_BENCHMARK=1 to run the fixed-rate model";
    }

    const auto payload = make_payload();
    const std::vector<ScenarioConfig> configs = {
        {"local_only", "single", ScenarioKind::kLocalOnly},
        {"shared_egress", "shared", ScenarioKind::kSharedEgress},
        {"independent_egress", "independent",
         ScenarioKind::kIndependentEgress},
        {"assistant_offline", "independent+failover",
         ScenarioKind::kAssistantOffline},
    };

    std::vector<ScenarioResult> results;
    results.reserve(configs.size());
    for (const auto& config : configs) {
        auto result = run_scenario(config, payload);
        EXPECT_TRUE(result.completed)
            << config.name << ": " << result.error;
        results.push_back(std::move(result));
    }
    write_report(results);
}
