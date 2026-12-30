/**
 * @file download_dialog_policy.cpp
 * @brief UI-UX-005 Qt-free 新建下载高级选项与文件详情校验状态策略实现
 */

#include "download_dialog_policy.hpp"

#include <cmath>

namespace falcon::desktop::download_dialog_policy {

int changed_count(const AdvancedOptions& current, const AdvancedOptions& defaults)
{
    int count = 0;
    if (current.connections != defaults.connections) ++count;
    if (std::fabs(current.seed_ratio - defaults.seed_ratio) > 1e-9) ++count;
    if (current.seed_time_minutes != defaults.seed_time_minutes) ++count;
    if (current.user_agent != defaults.user_agent) ++count;
    if (current.referrer != defaults.referrer) ++count;
    if (current.cookies != defaults.cookies) ++count;
    return count;
}

std::string advanced_toggle_label(int changed)
{
    if (changed <= 0) return "高级选项";
    return "高级选项 · 已改 " + std::to_string(changed) + " 项";
}

VerificationState verification_state(bool has_report, bool metadata_known,
                                      const std::string& verdict)
{
    if (has_report) {
        if (verdict == "in_progress") return VerificationState::Verifying;
        if (verdict == "passed") return VerificationState::Passed;
        if (verdict == "failed") return VerificationState::Failed;
    }
    return metadata_known ? VerificationState::Unset : VerificationState::AwaitingMetadata;
}

std::string verification_label(VerificationState state)
{
    switch (state) {
        case VerificationState::AwaitingMetadata: return "等待元数据";
        case VerificationState::Verifying: return "校验中";
        case VerificationState::Passed: return "通过";
        case VerificationState::Failed: return "失败";
        case VerificationState::Unset: break;
    }
    return "未设置校验";
}

} // namespace falcon::desktop::download_dialog_policy
