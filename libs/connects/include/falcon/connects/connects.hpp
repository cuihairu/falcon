/**
 * @file connects.hpp
 * @brief Falcon::connects — 设备互联 SDK 的独立构建入口（DLC-070）
 *
 * 本目标刻意只提供生命周期入口，不引入下载引擎、账号或 Qt。设备身份、
 * 发现、配对、通道、设备组和授权在后续 DLC-071～077 中逐步迁入本库；
 * 本文件与实现不得引用 falcon_core / falcon_protocols / account / Qt 类型。
 *
 * 外部程序仅链接 Falcon::connects 即可 initialize / shutdown。
 */

#pragma once

#include <cstdint>

namespace falcon::connects {

/// 初始化结果。
enum class InitStatus : std::uint8_t {
    Ok = 0,            ///< 首次初始化成功
    AlreadyInitialized,///< 已初始化，重复调用不重复分配资源
};

/// 关闭结果。
enum class ShutdownStatus : std::uint8_t {
    Ok = 0,            ///< 关闭成功
    NotInitialized,    ///< 未初始化，空操作
};

/// 初始化互联 SDK。幂等：多次调用返回 AlreadyInitialized，不改变状态。
InitStatus initialize();

/// 关闭互联 SDK 并释放本库持有的资源。幂等：未初始化时返回 NotInitialized。
ShutdownStatus shutdown();

/// 当前是否已初始化。
bool is_initialized() noexcept;

}  // namespace falcon::connects
