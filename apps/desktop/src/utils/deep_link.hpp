/**
 * @file deep_link.hpp
 * @brief falcon:// 深链参数提取
 * @author Falcon Team
 * @date 2026-12-03
 */

#pragma once

#include <QString>

namespace falcon::desktop {

/**
 * @brief 从 falcon://add?url=<链接> 深链中提取内层下载链接
 *
 * QUrlQuery::queryItemValue 默认 PrettyDecoded 只还原查询分隔符（%3D→=），
 * thunder:// 这类内层 ':'/'/' 依赖百分号编码的链接会带着 %3A%2F%2F 原样
 * 进来，UrlDetector 判为 Invalid URL（LINK-007 桌面入口验收实锤）——
 * 必须显式 FullyDecoded。未编码形态在首个 '=' 处断键值，base64 尾部
 * 双 '=' 完整保留，两种形态解出同一链接。
 *
 * @param falcon_url 深链原文（如 falcon://add?url=thunder%3A%2F%2F…%3D）
 * @return url 参数解码值；非法 URL / 无该参数时返回空串
 */
QString falcon_deep_link_url(const QString& falcon_url);

}  // namespace falcon::desktop
