/**
 * @file qr_code.hpp
 * @brief 轻量 QR Code 生成器（字节模式 / 纠错级别 M / 版本 1-3，单块）
 *
 * 自包含实现，不依赖第三方库。码串较短（6 位展示码）时版本 1 即可容纳，
 * 生成的图像是标准 QR Code Model 2，可被手机相机正常扫描。
 */
#pragma once

#include <QImage>
#include <QString>

namespace falcon::desktop {

/**
 * 生成 QR 码图像。
 * @param text    编码内容（UTF-8 字节）
 * @param border  静默区宽度（模块数，默认 4，QR 规范要求至少 4）
 * @param scale   单模块像素数（默认 6）
 * @return 黑白图像；内容过长（超过版本 3-M 容量）返回空 QImage
 */
QImage make_qr_image(const QString& text, int border = 4, int scale = 6);

/**
 * @brief 解码图中的第一个二维码（UI-SEND-007 桌面扫码）
 *
 * 内部走 vendored quirc（utils/quirc/，ISC，见其 README）。灰度化后逐行喂入，
 * 图内无码 / 全部不可读 / 图为空返回空串；多个码取第一个可读的。
 *
 * @param image 任意 Qt 支持格式的截图 / 图像
 * @return 解码文本（UTF-8）；无码返回空串
 */
QString decode_qr_image(const QImage& image);

} // namespace falcon::desktop
