/**
 * @file linux_tray_exit_policy.hpp
 * @brief UI-UX-009 Qt-free Linux no-tray exit confirmation policy
 */

#pragma once

#include <string>

namespace falcon::desktop::linux_tray_exit_policy {

enum class Choice { Cancel, Minimize, Exit };

struct Prompt {
    std::string title;
    std::string body;
    std::string cancel_label;
    std::string minimize_label;
    std::string exit_label;
};

/// 仅当配置了「关闭时最小化到托盘」但系统无可用托盘时需要确认
bool prompt_required(bool tray_available, bool close_to_tray);

Prompt make_prompt();

/// 无系统托盘时主窗口展示的诚实提示（对应原型 linux-desktop.html .fallback）
std::string fallback_notice();

/// 自定义按钮序号（0=取消 / 1=最小化 / 2=退出）映射到明确选择
Choice choice_from_button(int button_index);

} // namespace falcon::desktop::linux_tray_exit_policy
