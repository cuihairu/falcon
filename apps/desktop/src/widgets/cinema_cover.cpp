#include "widgets/cinema_cover.hpp"

#include <QFileInfo>
#include <QPainter>
#include <QPainterPath>

#include <array>
#include <cmath>

namespace falcon::desktop::proto {
namespace {
struct Scene {
    QRgb sky, horizon, land;
};
constexpr std::array<Scene, 6> scenes{{
    {0x102745, 0xffad7d, 0x0c172a},
    {0x064942, 0xf9df92, 0x0b2830},
    {0x003d60, 0x6dd8da, 0x00445d},
    {0x83283f, 0xffb750, 0x241c27},
    {0x321455, 0xda83b9, 0x170f30},
    {0x143b4e, 0xe3efe4, 0x143949}
}};

int variation(const QString& name)
{
    unsigned v = 0;
    for (const auto ch : name) v = v * 31 + ch.unicode();
    return static_cast<int>((v ^ (v >> 9)) % scenes.size());
}
} // namespace

CinemaCover::CinemaCover(const media::Entry& entry, bool banner, int versions, QWidget* parent)
    : QAbstractButton(parent), entry_(entry), banner_(banner), versions_(versions),
      theme_(variation(entry.title()))
{
    setObjectName(banner ? "cinemaFeature" : "cinemaTile");
    setAccessibleName(tr("查看详情 · %1 %2").arg(entry.title(), entry.caption()));
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setToolTip(entry.title().toHtmlEscaped() + "\n" + entry.path.toHtmlEscaped());
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    if (banner) setFixedHeight(188);
}

void CinemaCover::set_art(const QImage& image)
{
    art_ = image;
    update();
}

QSize CinemaCover::sizeHint() const
{
    return banner_ ? QSize(360, 188) : QSize(100, 204);
}

void CinemaCover::draw_text(QPainter& p, QRect area, const QString& text, int pixels,
                            const QColor& color, bool bold) const
{
    QFont f = font();
    f.setPixelSize(pixels);
    f.setBold(bold);
    p.setFont(f);
    p.setPen(color);
    const auto label = p.fontMetrics().elidedText(text.simplified(), Qt::ElideRight, area.width());
    p.drawText(area, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine, label);
}

void CinemaCover::draw_scene(QPainter& p, QRectF area) const
{
    const auto& scene = scenes.at(banner_ ? 0 : theme_);
    const auto w = area.width(), h = area.height();
    QLinearGradient sky(0, 0, 0, h * .79);
    sky.setColorAt(0, QColor::fromRgb(scene.sky));
    sky.setColorAt(1, QColor::fromRgb(scene.horizon));
    p.fillRect(area, sky);
    p.setPen(Qt::NoPen);
    for (int i = 0; i < int(w * .6); ++i) {
        p.setBrush(QColor(255, 255, 255, 60 + i * 37 % 120));
        const double x = std::fmod(i * .61803399, 1.) * w;
        const double y = std::fmod(i * i * .03731, 1.) * h * .56;
        p.drawEllipse(QPointF(x, y), .6, .6);
    }
    const QPointF sun(banner_ ? w * .74 : w * .5, h * .34);
    const double radius = h * (banner_ ? .235 : .111);
    p.setBrush(QColor(255, 247, 204));
    p.drawEllipse(sun, radius, radius);
    if (banner_ || theme_ == 0) {
        p.save();
        p.translate(sun);
        p.rotate(-18);
        p.setPen(QPen(QColor(255, 244, 215, 220), 1.3));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QPointF(), radius * 2.25, radius * .23);
        p.restore();
    }
    if (!banner_ && theme_ == 4) {
        p.setPen(Qt::NoPen);
        for (int i = 0; i < 14; ++i) {
            const qreal top = h * (.31 + .24 * (1. + std::sin(i * .5 - 1.8)) / 2.);
            p.setBrush(i % 2 ? QColor(38, 14, 61) : QColor(23, 16, 53));
            p.drawRect(QRectF(i * w / 14, top, w / 14 - .8, h - top));
        }
        return;
    }
    for (int layer = 0; layer < 4; ++layer) {
        QPainterPath ridge;
        ridge.moveTo(0, h);
        const int slices = int(w / 8) + 1;
        for (int i = 0; i <= slices; ++i) {
            const auto x = w * i / slices;
            const auto mix = layer * 27 + theme_ * 18;
            const auto y = h * (.56 + layer * .098 + .075 * std::sin(.043 * x + mix)
                              + .039 * std::sin(.081 * x - mix) + .025 * std::cos(.26 * x + mix));
            ridge.lineTo(x, y);
        }
        ridge.lineTo(w, h);
        auto color = QColor::fromRgb(scene.land);
        color.setAlpha(64 + 57 * layer);
        p.fillPath(ridge, color);
    }
    if (!banner_ && (theme_ == 2 || theme_ == 5)) {
        p.fillRect(QRectF(0, h * .64, w, h * .36), QColor::fromRgb(scene.land));
        for (int i = 0; i < 17; ++i) {
            const auto length = w * (.05 + (i * 53 % 11) / 40.);
            const auto x = w * (.5 + .07 * std::sin(i * 1.6)) - length / 2;
            p.fillRect(QRectF(x, h * (.65 + .017 * i), length, 1), QColor(202, 241, 254, 97 - i * 4));
        }
    }
}

void CinemaCover::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const QRect cover = rect().adjusted(0, 0, 0, banner_ ? 0 : -50);
    const auto w = cover.width();
    const auto h = cover.height();
    QPainterPath mask;
    mask.addRoundedRect(cover, banner_ ? 15 : 10, banner_ ? 15 : 10);
    p.save();
    p.setClipPath(mask);
    if (art_.isNull() || banner_) draw_scene(p, cover);
    if (!art_.isNull()) {
        if (banner_) {
            const auto image = art_.scaled(h * 2 / 3, h - 20, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            const QRect target(w * 4 / 5 - image.width() / 2, (h - image.height()) / 2,
                               image.width(), image.height());
            QPainterPath edge;
            edge.addRoundedRect(target, 8, 8);
            p.save();
            p.setClipPath(edge, Qt::IntersectClip);
            p.drawImage(target, image);
            p.restore();
        } else {
            const auto size = art_.size().scaled(cover.size(), Qt::KeepAspectRatioByExpanding);
            p.drawImage(QRect((w - size.width()) / 2, (h - size.height()) / 2, size.width(), size.height()), art_);
        }
    }
    if (banner_) {
        QLinearGradient fade(0, 0, w * .76, 0);
        fade.setColorAt(0, QColor(7, 18, 38, 250));
        fade.setColorAt(.63, QColor(7, 18, 38, 205));
        fade.setColorAt(1, QColor(7, 18, 38, 0));
        p.fillRect(cover, fade);
        const int space = w * 3 / 5 - 20;
        auto label = entry_.available ? tr("本地文件") : tr("文件离线");
        if (!entry_.caption().isEmpty()) label += "   /   " + entry_.caption();
        draw_text(p, {24, 21, space, 22}, label, 12, QColor(229, 239, 255));
        draw_text(p, {23, 46, space, 41}, entry_.title(), 28, Qt::white, true);
        auto desc = entry_.info.plot;
        if (desc.isEmpty()) desc = QFileInfo(entry_.path).fileName();
        draw_text(p, {24, 92, space, 20}, desc, 13, QColor(235, 242, 255));
        p.setBrush(isDown() ? QColor("#ad3708") : QColor(underMouse() ? "#e45616" : "#c93f04"));
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(QRect(24, 129, 85, 34), 9, 9);
        draw_text(p, {38, 129, 65, 34}, tr("查看详情"), 13, Qt::white, true);
    } else {
        const auto label = !entry_.available ? tr("离线") :
                           !entry_.info.show_title.isEmpty() ? tr("剧集") :
                           !entry_.identified ? tr("待识别") : tr("电影");
        const int width = label.size() * 11 + 14;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(8, 19, 38, 190));
        p.drawRoundedRect(QRect(w - width - 6, 6, width, 20), 6, 6);
        draw_text(p, {w - width + 1, 6, width - 10, 20}, label, 11, Qt::white, true);
        if (underMouse()) p.fillRect(cover, QColor(255, 255, 255, 22));
    }
    p.restore();
    if (!banner_) {
        auto ink = palette().color(QPalette::WindowText);
        draw_text(p, {0, h + 6, w, 21}, entry_.title(), 13, ink, true);
        ink.setAlpha(184);
        QString caption = entry_.caption();
        if (versions_ > 1)
            caption = entry_.info.show_title.isEmpty() ? tr("%1 个版本").arg(versions_)
                                                        : tr("%1 集").arg(versions_);
        if (caption.isEmpty()) caption = QFileInfo(entry_.path).suffix().toUpper();
        draw_text(p, {0, h + 27, w, 18}, caption, 12, ink);
    }
    if (hasFocus() || isDown()) {
        p.setPen(QPen(palette().color(QPalette::Highlight), 2));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(cover.adjusted(1, 1, -1, -1), banner_ ? 14 : 9, banner_ ? 14 : 9);
    }
}
} // namespace falcon::desktop::proto
