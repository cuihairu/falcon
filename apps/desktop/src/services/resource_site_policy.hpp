/**
 * @file resource_site_policy.hpp
 * @brief UI-UX-002 resource site summary, save feedback and candidate consent policy (Qt-free)
 */

#pragma once

#include "search_engine_catalog.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace falcon::desktop::resource_site_policy {

enum class ConfigState {
    ReadError,      ///< engines.json 损坏/不可读；绝不覆写原文件
    Empty,          ///< 尚未添加任何站点
    AllDisabled,    ///< 已配置但启用数为 0
    PartialEnabled, ///< 至少一个站点启用
};

struct Summary {
    ConfigState state = ConfigState::Empty;
    std::size_t total = 0u;
    std::size_t enabled = 0u;
    std::string title;          ///< 摘要行主文案
    std::string detail;         ///< 已启用站点列表 / 读取失败说明
    std::string action_label;   ///< 引导按钮文案
    std::vector<std::string> enabled_names;
};

/// 由目录加载结果与引擎集合推导唯一的摘要口径（设置页与发现页共用）。
Summary make_summary(bool loaded, const std::vector<CatalogEngine>& engines);

/// 启停写入失败时必须回滚开关与计数，并给用户可重试的明确反馈。
struct ToggleFeedback {
    bool keep_desired = false;  ///< false = 回滚到写入前状态
    std::string message;        ///< 自动保存成功 / 写入失败原因
    bool allow_retry = false;   ///< 写入失败时提供重试操作
};
ToggleFeedback toggle_feedback(bool persisted, bool desired_enabled,
                               const std::string& site_name);

/// 候选站点只作为待用户确认的配置模板：标明用途、请求目的地，
/// 加入后默认关闭，绝不因展示候选而自动联网。
struct CandidateSite {
    std::string name;
    std::string base_url;
    std::string search_path;
    std::string purpose;
    std::string destination;  ///< 实际请求目的地（域名或完整基址）
};

std::string candidate_label(const CandidateSite& candidate);
std::string candidate_confirmation(const CandidateSite& candidate);
CatalogEngine candidate_to_engine(const CandidateSite& candidate);

/// 站点行的启用文字（开关旁常显，避免只靠颜色区分）。
const char* enabled_label(bool enabled);

} // namespace falcon::desktop::resource_site_policy
