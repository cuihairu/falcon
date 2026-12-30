/**
 * @file tray_status.cpp
 * @brief 托盘状态面实现（todo UI-TRAY-001）
 *
 * 徽标绘制以传入边长为准、按比例缩放，保证 16px 托盘下徽标圆点约 5px
 * 仍清晰可辨；字形（下载箭头 / 暂停双条 / 完成对勾）用白色绘制。
 * 渲染不依赖平台（offscreen 可出图），Windows 托盘观感另行走查。
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "widgets/tray_status.hpp"

#include "services/tray_badge_policy.hpp"
#include "utils/format_utils.hpp"

#include <QApplication>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QSvgRenderer>

namespace falcon::desktop {

namespace {

/// 徽标配色（对齐 ui-next 屏 30 的 32 单位内嵌徽标）
constexpr auto kBadgeDownload = "#1463d6";
constexpr auto kBadgePaused = "#f5ad29";
constexpr auto kBadgeCompleted = "#098448";
constexpr auto kRingColor = "#ffffff";
constexpr auto kPausedGlyph = "#422400";

/// Base artwork: the Falcon app mark used by the window and application icon.
QPixmap base_logo_pixmap(int size_px)
{
    QPixmap pixmap(size_px, size_px);
    pixmap.fill(Qt::transparent);
    QSvgRenderer renderer(QStringLiteral(":/icons/falcon.svg"));
    {
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing, true);
        renderer.render(&painter, QRectF(pixmap.rect()));
    }
    return pixmap;
}

/// 在底图上叠加状态徽标（Idle 为素 logo，不画徽标）
void paint_badge(QPainter* painter, TrayActivity activity, int size_px)
{
    if (activity == TrayActivity::Idle) {
        return;
    }
    const auto badge_color = tray_badge_color(activity);
    const auto ring_color = QColor::fromString(kRingColor);
    const auto glyph_color = activity == TrayActivity::Paused
                                 ? QColor::fromString(kPausedGlyph)
                                 : ring_color;

    // UI-UX-007：32 单位内嵌徽标（中心 22/32，半径 9/32，白环 2/32），
    // 外缘恰好落在画布右下边界内，不再出现 16/20/24/32 像素裁切。
    const auto geo = tray_badge_policy::geometry();
    const double side = static_cast<double>(size_px);
    const double radius = geo.radius_ratio * side;
    const double cx = geo.center_ratio * side;
    const double cy = geo.center_ratio * side;
    const QRectF badge(QRectF(cx - radius, cy - radius, radius * 2, radius * 2));

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    QPen ring(ring_color);
    ring.setWidthF(geo.ring_width_ratio * side);
    painter->setPen(ring);
    painter->setBrush(QBrush(badge_color));
    painter->drawEllipse(badge);
    painter->setPen(QPen(Qt::NoPen));
    painter->setBrush(QBrush(glyph_color));

    // 字形按徽标半径 u=9 归一化，与原型 32 单位路径同构
    const double u = radius;
    switch (activity) {
        case TrayActivity::Downloading: {
            QPen glyph(glyph_color, (2.8 / 9.0) * u, Qt::SolidLine,
                       Qt::RoundCap, Qt::RoundJoin);
            painter->setPen(glyph);
            painter->setBrush(Qt::NoBrush);
            painter->drawLine(QPointF(cx, cy - (5.2 / 9.0) * u),
                             QPointF(cx, cy + (4.8 / 9.0) * u));
            painter->drawLine(QPointF(cx - 0.5 * u, cy - (0.4 / 9.0) * u),
                             QPointF(cx, cy + 0.5 * u));
            painter->drawLine(QPointF(cx, cy + 0.5 * u),
                             QPointF(cx + 0.5 * u, cy - (0.4 / 9.0) * u));
            break;
        }
        case TrayActivity::Paused: {
            QPen glyph(glyph_color, (3.0 / 9.0) * u, Qt::SolidLine,
                       Qt::SquareCap, Qt::BevelJoin);
            painter->setPen(glyph);
            painter->setBrush(Qt::NoBrush);
            painter->drawLine(QPointF(cx - (2.5 / 9.0) * u, cy - 0.5 * u),
                             QPointF(cx - (2.5 / 9.0) * u, cy + 0.5 * u));
            painter->drawLine(QPointF(cx + (2.5 / 9.0) * u, cy - 0.5 * u),
                             QPointF(cx + (2.5 / 9.0) * u, cy + 0.5 * u));
            break;
        }
        case TrayActivity::Completed: {
            QPen glyph(glyph_color, (2.8 / 9.0) * u, Qt::SolidLine,
                       Qt::RoundCap, Qt::RoundJoin);
            painter->setPen(glyph);
            painter->setBrush(Qt::NoBrush);
            painter->drawLine(QPointF(cx - (4.4 / 9.0) * u, cy + (0.2 / 9.0) * u),
                             QPointF(cx - (1.3 / 9.0) * u, cy + (3.3 / 9.0) * u));
            painter->drawLine(QPointF(cx - (1.3 / 9.0) * u, cy + (3.3 / 9.0) * u),
                             QPointF(cx + 0.5 * u, cy - (3.0 / 9.0) * u));
            break;
        }
        case TrayActivity::Idle:
            break;
    }
    painter->restore();
}

}  // namespace

TrayActivity tray_activity(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks)
{
    bool has_paused = false;
    bool has_completed = false;
    for (const auto& snap : tasks) {
        switch (snap.status) {
            case falcon::TaskStatus::Pending:
            case falcon::TaskStatus::Preparing:
            case falcon::TaskStatus::Downloading:
                return TrayActivity::Downloading;  // 活动任务优先于一切
            case falcon::TaskStatus::Paused:
                has_paused = true;
                break;
            case falcon::TaskStatus::Completed:
                has_completed = true;
                break;
            default:
                break;
        }
    }
    if (has_paused) {
        return TrayActivity::Paused;
    }
    if (has_completed) {
        return TrayActivity::Completed;
    }
    return TrayActivity::Idle;
}

QColor tray_badge_color(TrayActivity activity)
{
    switch (activity) {
        case TrayActivity::Downloading:
            return QColor::fromString(kBadgeDownload);
        case TrayActivity::Paused:
            return QColor::fromString(kBadgePaused);
        case TrayActivity::Completed:
            return QColor::fromString(kBadgeCompleted);
        case TrayActivity::Idle:
            return QColor();
    }
    return QColor();
}

QString tray_activity_label(TrayActivity activity)
{
    switch (activity) {
        case TrayActivity::Idle:
            return QCoreApplication::translate("TrayStatus", "空闲");
        case TrayActivity::Downloading:
            return QCoreApplication::translate("TrayStatus", "下载中");
        case TrayActivity::Paused:
            return QCoreApplication::translate("TrayStatus", "已暂停");
        case TrayActivity::Completed:
            return QCoreApplication::translate("TrayStatus", "有完成");
    }
    return QString();
}

QString tray_tooltip_text(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks,
                          std::uint64_t download_speed)
{
    const TrayActivity activity = tray_activity(tasks);
    int active = 0;
    int paused = 0;
    for (const auto& snap : tasks) {
        switch (snap.status) {
            case falcon::TaskStatus::Downloading:
            case falcon::TaskStatus::Preparing:
            case falcon::TaskStatus::Pending:
                ++active;
                break;
            case falcon::TaskStatus::Paused:
                ++paused;
                break;
            default:
                break;
        }
    }

    QString count;
    if (activity == TrayActivity::Downloading) {
        count = QCoreApplication::translate("TrayStatus", "（%1 个任务 · %2）")
                    .arg(active)
                    .arg(fmt::speed(download_speed));
    } else if (activity == TrayActivity::Paused) {
        count = QCoreApplication::translate("TrayStatus", "（%1 个暂停）")
                    .arg(paused);
    }

    return QCoreApplication::translate("TrayStatus", "Falcon 下载器 · %1%2")
        .arg(tray_activity_label(activity), count);
}

QString tray_status_summary(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks,
                            std::uint64_t download_speed)
{
    const TrayActivity activity = tray_activity(tasks);
    int active = 0;
    int paused = 0;
    int completed = 0;
    for (const auto& snap : tasks) {
        switch (snap.status) {
            case falcon::TaskStatus::Pending:
            case falcon::TaskStatus::Preparing:
            case falcon::TaskStatus::Downloading:
                ++active;
                break;
            case falcon::TaskStatus::Paused:
                ++paused;
                break;
            case falcon::TaskStatus::Completed:
                ++completed;
                break;
            default:
                break;
        }
    }
    tray_badge_policy::State state = tray_badge_policy::State::Idle;
    int count = 0;
    QString speed;
    switch (activity) {
        case TrayActivity::Downloading:
            state = tray_badge_policy::State::Downloading;
            count = active;
            speed = fmt::speed(download_speed);
            break;
        case TrayActivity::Paused:
            state = tray_badge_policy::State::Paused;
            count = paused;
            break;
        case TrayActivity::Completed:
            state = tray_badge_policy::State::Completed;
            count = completed;
            break;
        case TrayActivity::Idle:
            break;
    }
    return QString::fromStdString(tray_badge_policy::summary(
        state, count, speed.toStdString()));
}

QIcon tray_icon(TrayActivity activity, int size_px)
{
    QPixmap pixmap = base_logo_pixmap(size_px);
    {
        QPainter painter(&pixmap);
        paint_badge(&painter, activity, size_px);
    }
    return QIcon(pixmap);
}

}  // namespace falcon::desktop
