/**
 * @file resource_site_policy.cpp
 * @brief UI-UX-002 resource site policy implementation
 */

#include "resource_site_policy.hpp"

#include <algorithm>

namespace falcon::desktop::resource_site_policy {

Summary make_summary(bool loaded, const std::vector<CatalogEngine>& engines)
{
    Summary result;
    result.total = engines.size();
    if (!loaded) {
        result.state = ConfigState::ReadError;
        result.title = "无法读取资源站配置";
        result.detail = "配置文件格式无效或不可读，已保留原文件，请检查后重试";
        result.action_label = "重试读取";
        return result;
    }
    for (const auto& engine : engines) {
        if (engine.enabled) {
            ++result.enabled;
            result.enabled_names.push_back(engine.name);
        }
    }
    if (result.total == 0u) {
        result.state = ConfigState::Empty;
        result.title = "尚未添加资源站";
        result.detail = "添加自定义站点，或在高级配置中选择候选站点模板";
        result.action_label = "添加资源站";
    } else if (result.enabled == 0u) {
        result.state = ConfigState::AllDisabled;
        result.title = "已配置 " + std::to_string(result.total) + " 个站点 · 已启用 0 个";
        result.detail = "全部站点已关闭，搜索入口暂不可用；可在设置页「资源站」页签单独启用";
        result.action_label = "管理并启用";
    } else {
        result.state = ConfigState::PartialEnabled;
        result.title = "已启用 " + std::to_string(result.enabled) + " / " +
                       std::to_string(result.total) + " 个站点";
        result.detail = "搜索时并发请求以下站点";
        result.action_label = "管理资源站";
        std::sort(result.enabled_names.begin(), result.enabled_names.end());
    }
    return result;
}

ToggleFeedback toggle_feedback(bool persisted, bool desired_enabled,
                               const std::string& site_name)
{
    ToggleFeedback feedback;
    feedback.keep_desired = persisted;
    if (persisted) {
        feedback.message = desired_enabled
                               ? ("已启用「" + site_name + "」，自动保存到配置文件，下次搜索生效")
                               : ("已关闭「" + site_name + "」，自动保存到配置文件，下次搜索生效");
    } else {
        feedback.message = "写入失败，已恢复「" + site_name +
                           "」原开关与计数，配置文件未改动；可重试";
        feedback.allow_retry = true;
    }
    return feedback;
}

std::string candidate_label(const CandidateSite& candidate)
{
    return "添加 " + candidate.name + " · " + candidate.destination +
           "（" + candidate.purpose + "）";
}

std::string candidate_confirmation(const CandidateSite& candidate)
{
    return "候选站点「" + candidate.name + "」用途：" + candidate.purpose +
           "\n请求目的地：" + candidate.destination +
           "\n\n添加后默认关闭，不会自动联网；只有你手动启用并搜索时才会向该目的地发送关键词。";
}

CatalogEngine candidate_to_engine(const CandidateSite& candidate)
{
    CatalogEngine engine;
    engine.name = candidate.name;
    engine.base_url = candidate.base_url;
    engine.search_path = candidate.search_path;
    engine.enabled = false;  // 用户显式确认添加后仍保持关闭，联网前再选择
    return engine;
}

const char* enabled_label(bool enabled)
{
    return enabled ? "已启用" : "已关闭";
}

} // namespace falcon::desktop::resource_site_policy
