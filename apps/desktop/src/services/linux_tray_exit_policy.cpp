/**
 * @file linux_tray_exit_policy.cpp
 * @brief UI-UX-009 Linux no-tray exit confirmation implementation
 */

#include "linux_tray_exit_policy.hpp"

namespace falcon::desktop::linux_tray_exit_policy {

bool prompt_required(bool tray_available, bool close_to_tray)
{
    return close_to_tray && !tray_available;
}

Prompt make_prompt()
{
    return Prompt{
        "退出 Falcon？",
        "当前桌面没有可用系统托盘，无法隐藏到状态图标。"
        "退出后将停止本次传输；也可以最小化窗口，让任务继续运行。",
        "取消",
        "最小化",
        "退出",
    };
}

std::string fallback_notice()
{
    return "当前桌面未提供状态图标。可最小化窗口，关闭时会询问是否退出。";
}

Choice choice_from_button(int button_index)
{
    switch (button_index) {
        case 1: return Choice::Minimize;
        case 2: return Choice::Exit;
        default: return Choice::Cancel;
    }
}

} // namespace falcon::desktop::linux_tray_exit_policy
