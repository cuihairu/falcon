/**
 * @file falcon_id.hpp
 * @brief Falcon ID 分配：FLCN- + 5+5 Crockford Base32（A8：50 bit 随机，
 *        调用方负责插库查重重试）
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <string>

namespace falcon::accountd {

/// 生成一个 Falcon ID（"FLCN-XXXXX-XXXXX"，Crockford 字母表——不含
/// I/L/O/U，展示与手抄歧义面最小；与设备显示码同族观感）
std::string generate_falcon_id();

/// 校验 Falcon ID 形状（查找面用：便于把「形状不对」与「不存在」
/// 一样按 not_found 泛化处理）
bool is_valid_falcon_id_shape(const std::string& id);

} // namespace falcon::accountd
