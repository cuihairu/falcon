/**
 * @file format_utils.hpp
 * @brief Human-readable byte / speed / duration / ETA formatters (header-only)
 *
 * Single source of truth for the cross-page quantity texts. DownloadPage's
 * static formatters and the task-detail dialog both delegate here, so the
 * table column, the detail cells and the detail sub-line never drift apart
 * (this header replaces the per-file copies that used to live in
 * download_page_actions.cpp).
 *
 * @author Falcon Team
 * @date 2026-12-07
 */

#pragma once

#include <rpc/aria2_snapshots.hpp>

#include <QObject>
#include <QString>
#include <QtGlobal>

#include <cstdint>

namespace falcon::desktop::fmt {

/** 字节数 → "1.0 KB"（<1 KB 保持整数 "42 B"；封顶 TB） */
inline QString bytes(std::uint64_t value)
{
    static const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    int unit = 0;
    double size = static_cast<double>(value);
    while (size >= 1024.0 && unit < 4) {
        size /= 1024.0;
        ++unit;
    }
    if (unit == 0) {
        return QString::number(value) + " B";
    }
    return QString("%1 %2").arg(size, 0, 'f', 1).arg(units[unit]);
}

/** 速率 → "1.0 MB/s"（零速也是真实读数，显示 "0 B/s" 不用占位符） */
inline QString speed(std::uint64_t bytes_per_second)
{
    if (bytes_per_second == 0) {
        return QStringLiteral("0 B/s");
    }
    return bytes(bytes_per_second) + QStringLiteral("/s");
}

/** 秒数紧凑格式（"42秒"/"3分24秒"/"1时23分"/"2天5时"） */
inline QString duration(std::uint64_t seconds)
{
    if (seconds >= 86400) {
        return QObject::tr("%1天%2时").arg(seconds / 86400).arg((seconds % 86400) / 3600);
    }
    if (seconds >= 3600) {
        return QObject::tr("%1时%2分").arg(seconds / 3600).arg((seconds % 3600) / 60);
    }
    if (seconds >= 60) {
        return QObject::tr("%1分%2秒").arg(seconds / 60).arg(seconds % 60);
    }
    return QObject::tr("%1秒").arg(seconds);
}

/**
 * @brief 剩余时间 = (total-downloaded)/speed，"剩余 X"。
 *
 * 未知大小(total=0)、零速或已下载完返回空串——空值优先于误导数字
 * (除零/无穷大)。向上取整：1 秒内完成也显示 "1秒"，进度刷新周期内
 * 不闪 "0秒"。
 */
inline QString remaining_time(const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    if (snapshot.total_bytes == 0 || snapshot.speed == 0 ||
        snapshot.downloaded_bytes >= snapshot.total_bytes) {
        return QString();
    }
    const std::uint64_t remaining_bytes =
        snapshot.total_bytes - snapshot.downloaded_bytes;
    const std::uint64_t seconds =
        (remaining_bytes + snapshot.speed - 1) / snapshot.speed;
    return QObject::tr("剩余 %1").arg(duration(seconds));
}

} // namespace falcon::desktop::fmt
