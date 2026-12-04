/**
 * @file autostart.hpp
 * @brief 开机自启动开关（todo UI-TRAY-002）：托盘菜单一键启停
 *
 * 单一事实源 = 平台注册本体（不另落 QSettings）：
 *  - Windows：HKCU\Software\Microsoft\Windows\CurrentVersion\Run 值 "Falcon"
 *  - Linux：XDG autostart（$XDG_CONFIG_HOME/autostart/falcon-desktop.desktop）
 *  - macOS：~/Library/LaunchAgents/io.github.cuihairu.falcon.plist
 *
 * Windows 注册面在 services/autostart_win.hpp（无 Qt 依赖），同一份源码
 * 可被真实 Windows 主机上的独立探针编译执行（本单 Windows 腿验收）。
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#pragma once

#include <QString>

namespace falcon::desktop::autostart {

/// 传空时取 QCoreApplication::applicationFilePath()
using ProgramPath = QString;

/// 当前是否已注册开机自启动（program 为空时取当前进程路径）
bool enabled();

/// 读取注册的启动命令（未注册返回空串；测试与诊断用）
QString registered_command();

/**
 * @brief 启用/停用开机自启动
 * @param on true=注册；false=移除（未注册时静默成功）
 * @param program 可执行文件绝对路径；空 = 当前进程
 * @param error 失败原因（可选）
 * @return 成功 true；失败时 *error 带原因，开关应回翻
 */
bool set_enabled(bool on, const ProgramPath& program = ProgramPath(),
                 QString* error = nullptr);

/// 启动命令形态：带引号的绝对路径（路径含空格必须引号包裹）
QString quoted_command(const ProgramPath& program);

}  // namespace falcon::desktop::autostart
