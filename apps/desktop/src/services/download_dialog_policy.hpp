/**
 * @file download_dialog_policy.hpp
 * @brief UI-UX-005 Qt-free 新建下载高级选项与文件详情校验状态策略
 */

#pragma once

#include <string>

namespace falcon::desktop::download_dialog_policy {

struct AdvancedOptions {
    int connections = 4;
    double seed_ratio = 1.0;
    int seed_time_minutes = 0;
    std::string user_agent = "Falcon/1.0";
    std::string referrer;
    std::string cookies;
};

/// 相对默认值统计实际改动的高级项数量（逐字段比较，不把空白误算作改动）
int changed_count(const AdvancedOptions& current,
                  const AdvancedOptions& defaults = AdvancedOptions{});

/// 收起时提示已改项数；未改动时保持「高级选项」原文
std::string advanced_toggle_label(int changed);

enum class VerificationState { Unset, AwaitingMetadata, Verifying, Passed, Failed };

/// verdict: "" / "in_progress" / "passed" / "failed"
VerificationState verification_state(bool has_report, bool metadata_known,
                                      const std::string& verdict);

std::string verification_label(VerificationState state);

} // namespace falcon::desktop::download_dialog_policy
