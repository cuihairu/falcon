#include "widgets/speed_float_widget.hpp"

#include "utils/theme_tokens.hpp"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QEnterEvent>
#include <QFile>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QCursor>
#include <QPainter>
#include <QPainterPath>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QShowEvent>
#include <QSvgRenderer>
#include <QTimer>
#include <QtMath>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>

namespace falcon::desktop {
namespace {

constexpr int kDetailWidths[] = {240, 280, 320};
constexpr int kCapsuleHeights[] = {52, 60, 68};
constexpr int kShadowPadding = 12;
// 贴边收起：可见窄条宽度（不含阴影留白），悬停/拖动即展开
constexpr int kDockSliverWidth = 18;
constexpr int kDockSliverLength = 56;
// 拖放落点距屏幕边缘多少像素内判定为「贴边」
constexpr int kDockSnapDistance = 8;
// 悬停明细最多展示的任务条数
constexpr int kHoverDetailMaxTasks = 5;

// Checked means the speed strip is visible. The detail card is a separate view.
class SpeedCapsule final : public QToolButton {
public:
    explicit SpeedCapsule(QWidget* parent) : QToolButton(parent)
    {
        setObjectName("floatCompactButton");
        setCursor(Qt::PointingHandCursor);
        setCheckable(true);
        setAutoRaise(true);
        wave_.setInterval(50);
        connect(&wave_, &QTimer::timeout, this, [this] {
            phase_ = (phase_ + 1) % 64;
            update();
        });
    }

    void set_colors(const ThemeTokens& colors)
    {
        colors_ = colors;
        QFile glyph(QStringLiteral(":/icons/falcon-glyph.svg"));
        if (glyph.open(QIODevice::ReadOnly)) {
            falcon_.load(glyph.readAll().replace("currentColor", colors_.accent.name().toLatin1()));
        }
        update();
    }

    void set_speed(const QString& speed, int preset, double progress)
    {
        number_ = speed.section(' ', 0, 0);
        unit_ = speed.section(' ', 1);
        progress_ = qBound(0.0, progress, 1.0);
        sync_wave();
        const auto hint = isChecked() ? tr("点击六边形收起，点击速度查看详情") : tr("点击显示速度，拖动移动位置");
        setToolTip(hint);
        setAccessibleName(tr("下载速度 %1，%2").arg(speed, hint));
        number_font_ = unit_font_ = font();
        number_font_.setWeight(QFont::ExtraBold);
        number_font_.setPixelSize(17);
        number_font_.setLetterSpacing(QFont::AbsoluteSpacing, -0.5);
        unit_font_.setWeight(QFont::DemiBold);
        unit_font_.setPixelSize(11);
        const qreal text_width = QFontMetricsF(number_font_).horizontalAdvance(number_) +
                                 QFontMetricsF(unit_font_).horizontalAdvance(unit_);
        const int height = kCapsuleHeights[preset];
        scale_ = height / 52.0;
        setFixedSize(qCeil((isChecked() ? qMax(130.0, 82.0 + text_width) : 46.0) * scale_), height);
        update();
    }

protected:
    void showEvent(QShowEvent* event) override
    {
        QToolButton::showEvent(event);
        sync_wave();
    }

    void hideEvent(QHideEvent* event) override
    {
        wave_.stop();
        QToolButton::hideEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (isChecked() && isDown() && event->button() == Qt::LeftButton &&
            event->position().x() >= 45 * scale_ && rect().contains(event->pos())) {
            setDown(false);
            static_cast<SpeedFloatWidget*>(parentWidget())->setCompact(false);
            return;
        }
        QToolButton::mouseReleaseEvent(event);
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(scale_, scale_);
        const qreal end = width() / scale_ - 1;
        const auto accent = isDown() ? colors_.accent_pressed :
                            underMouse() ? colors_.accent_hover : colors_.accent;
        // The hexagon's right edge is the full height of the speed strip.
        // Trace only the outside so the join has neither a seam nor a shadow.
        QPainterPath outline;
        outline.moveTo(23, 1);
        outline.lineTo(45, 13.5);
        if (isChecked()) {
            outline.lineTo(end - 6, 13.5);
            outline.quadTo(end, 13.5, end, 19.5);
            outline.lineTo(end, 32.5);
            outline.quadTo(end, 38.5, end - 6, 38.5);
        }
        outline.lineTo(45, 38.5);
        outline.lineTo(23, 51);
        outline.lineTo(1, 38.5);
        outline.lineTo(1, 13.5);
        outline.closeSubpath();

        p.fillPath(outline, colors_.card);
        QLinearGradient tint(32, 0, 54, 0);
        tint.setColorAt(0, colors_.accent_soft);
        tint.setColorAt(1, Qt::transparent);
        p.fillPath(outline, tint);
        if (progress_ > 0) {
            // Keep the water lighter than the solid theme-colored mark.
            const qreal level = 51 - 50 * progress_;
            const qreal amplitude = qMin(1.8, qMin(level - 1, 51 - level));
            QPainterPath water;
            water.moveTo(0, 52);
            for (int x = 0; x <= 54; ++x)
                water.lineTo(x, level + amplitude * qSin(0.14 * x + phase_ * 2 * M_PI / 64));
            water.lineTo(54, 52);
            water.closeSubpath();
            p.save();
            p.setClipPath(outline);
            p.setClipPath(water, Qt::IntersectClip);
            QLinearGradient wash(31, 0, 54, 0);
            QColor liquid = accent;
            liquid.setAlphaF(0.26f);
            wash.setColorAt(0, liquid);
            wash.setColorAt(1, isChecked() ? QColor(Qt::transparent) : liquid);
            p.fillRect(QRectF(0, 0, 54, 52), wash);
            p.restore();
        }
        falcon_.render(&p, QRectF(6, 9, 34, 34));
        p.setPen(QPen(accent, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(outline);
        if (!isChecked()) return;

        p.setPen(accent);
        p.setFont(number_font_);
        const qreal x = 55;
        const qreal baseline = 32;
        p.drawText(QPointF(x, baseline), number_);
        const qreal units_x = x + QFontMetricsF(number_font_).horizontalAdvance(number_) + 3;
        p.setFont(unit_font_);
        p.drawText(QPointF(units_x, baseline), unit_);
        p.setPen(QPen(colors_.text_secondary, 1.1, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(end - 12, 31), QPointF(end - 12, 24));
        p.drawLine(QPointF(end - 14, 26), QPointF(end - 12, 24));
        p.drawLine(QPointF(end - 10, 26), QPointF(end - 12, 24));
    }

private:
    void sync_wave()
    {
        const bool animate = isVisible() && progress_ > 0 && progress_ < 1;
        if (animate && !wave_.isActive()) wave_.start();
        if (!animate) wave_.stop();
    }

    QTimer wave_;
    int phase_ = 0;
    qreal progress_ = 0;
    QSvgRenderer falcon_;
    ThemeTokens colors_;
    QFont number_font_, unit_font_;
    QString number_, unit_;
    qreal scale_ = 1;
};

void add_shadow(QWidget* surface, int blur)
{
    auto* effect = new QGraphicsDropShadowEffect(surface);
    effect->setBlurRadius(blur);
    effect->setOffset(0, 2);
    effect->setColor(QColor(0, 0, 0, 46));
    surface->setGraphicsEffect(effect);
}

} // namespace

// Paint in a horizontal coordinate system and rotate the whole group for side docking.
class SpeedFloatDockPill final : public QWidget
{
public:
    explicit SpeedFloatDockPill(QWidget* parent = nullptr) : QWidget(parent)
    {
        setFixedSize(kDockSliverWidth, kDockSliverLength);
        setAttribute(Qt::WA_StyledBackground, false);
        setToolTip(tr("Expand speed float"));
    }

    void set_data(const QString& speed_text, bool active, const ThemeTokens& tokens)
    {
        speed_text_ = speed_text;
        active_ = active;
        tokens_ = tokens;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF rect(0.5, 0.5, width() - 1.0, height() - 1.0);
        p.setBrush(tokens_.card);
        p.setPen(QPen(tokens_.card_border, 1.0));
        p.drawRoundedRect(rect, 9, 9);

        p.translate(rect.center());
        if (height() > width()) p.rotate(90);
        // Center the visible glyphs, independent of font ascent and side bearings.
        QFont f = p.font();
        f.setPixelSize(10);
        QPainterPath text;
        text.addText(QPointF(), f, speed_text_);
        const QRectF bounds = text.boundingRect();
        constexpr qreal dot = 6, gap = 4, margin = 5;
        constexpr qreal available = kDockSliverLength - 2 * margin - dot - gap;
        const qreal scale = available / qMax(available, bounds.width());
        const qreal left = -(dot + gap + bounds.width() * scale) / 2;
        p.setPen(Qt::NoPen);
        p.setBrush(active_ ? tokens_.success : tokens_.accent);
        p.drawEllipse(QPointF(left + dot / 2, 0), dot / 2, dot / 2);
        p.translate((dot + gap) / 2, 0);
        p.scale(scale, scale);
        p.translate(-bounds.center());
        p.fillPath(text, tokens_.text);
    }

private:
    QString speed_text_{QStringLiteral("0")};
    bool active_ = false;
    ThemeTokens tokens_ = tokens_for(ThemeFamily::Warm, ThemeType::Light);
};


SpeedFloatWidget::SpeedFloatWidget(QWidget* parent)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint)
{
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setObjectName("speedFloat");
    setWindowOpacity(opacity_percent_ / 100.0);
    setCursor(Qt::SizeAllCursor);
    setToolTip(tr("拖动移动位置 · 右键更多操作"));
    setup_ui();
    restyle();
    setCompact(true);
}

SpeedFloatWidget::~SpeedFloatWidget() = default;

QString SpeedFloatWidget::format_speed(std::uint64_t bytes_per_second)
{
    const char* units[] = {"B/s", "KB/s", "MB/s", "GB/s", "TB/s", "PB/s", "EB/s"};
    int unit = 0;
    double speed = static_cast<double>(bytes_per_second);
    while (speed >= 1024.0 && unit < 6) {
        speed /= 1024.0;
        ++unit;
    }
    return QString("%1 %2").arg(speed, 0, 'f', unit == 0 ? 0 : 1).arg(QLatin1String(units[unit]));
}

void SpeedFloatWidget::setup_ui()
{
    auto* canvas = new QVBoxLayout(this);
    canvas->setSizeConstraint(QLayout::SetFixedSize);
    canvas->setContentsMargins(kShadowPadding, kShadowPadding, kShadowPadding, kShadowPadding);
    canvas->setSpacing(0);

    compact_button_ = new SpeedCapsule(this);
    compact_button_->installEventFilter(this);
    add_shadow(compact_button_, 9);
    dock_pill_ = new SpeedFloatDockPill(this);
    dock_pill_->installEventFilter(this);
    canvas->addWidget(dock_pill_, 0, Qt::AlignLeft | Qt::AlignTop);
    dock_pill_->hide();
    connect(compact_button_, &QToolButton::toggled, this, [this] { refresh_display(); });
    canvas->addWidget(compact_button_);

    card_ = new QFrame(this);
    card_->setObjectName("speedFloatCard");
    // Detail form is exactly this card, so hover must be tracked on it (the
    // top-level Enter/Leave alone is unreliable across child widgets).
    card_->installEventFilter(this);
    add_shadow(card_, 12);
    canvas->addWidget(card_);
    auto* body = new QVBoxLayout(card_);
    body->setContentsMargins(12, 8, 12, 9);
    body->setSpacing(6);

    auto* header = new QHBoxLayout;
    header->setSpacing(6);
    auto* title = new QLabel(tr("Falcon"), card_);
    title->setObjectName("floatTitle");
    header->addWidget(title);
    activity_dot_ = new QLabel(card_);
    activity_dot_->setObjectName("floatDot");
    activity_dot_->setFixedSize(6, 6);
    header->addWidget(activity_dot_);
    header->addStretch();
    auto* collapse = new QToolButton(card_);
    collapse->setObjectName("floatCollapseButton");
    collapse->setText(QStringLiteral("−"));
    collapse->setToolTip(tr("收起为六边形"));
    collapse->setAccessibleName(collapse->toolTip());
    collapse->setCursor(Qt::PointingHandCursor);
    collapse->setFixedSize(22, 20);
    connect(collapse, &QToolButton::clicked, this, [this] { setCompact(true); });
    header->addWidget(collapse);
    body->addLayout(header);

    auto* rates = new QHBoxLayout;
    rates->setSpacing(4);
    download_label_ = new QLabel(card_);
    download_label_->setObjectName("floatDownload");
    upload_label_ = new QLabel(card_);
    upload_label_->setObjectName("floatUpload");
    rates->addWidget(download_label_);
    rates->addStretch();
    rates->addWidget(upload_label_);
    body->addLayout(rates);

    progress_bar_ = new QProgressBar(card_);
    progress_bar_->setObjectName("floatProgressBar");
    progress_bar_->setRange(0, 100);
    progress_bar_->setTextVisible(false);
    progress_bar_->setFixedHeight(5);
    body->addWidget(progress_bar_);

    open_main_button_ = new QPushButton(card_);
    open_main_button_->setObjectName("floatOpenMainButton");
    open_main_button_->setCursor(Qt::PointingHandCursor);
    connect(open_main_button_, &QPushButton::clicked, this, &SpeedFloatWidget::open_main_requested);
    body->addWidget(open_main_button_);
}

void SpeedFloatWidget::contextMenuEvent(QContextMenuEvent* event)
{
    // B21②: 常用项右键菜单(穿透开启时窗口对输入透明,本事件不会到达)
    QMenu menu(this);
    menu.setAttribute(Qt::WA_DeleteOnClose, false);

    QAction* toggle = menu.addAction(
        preview_.running ? tr("暂停任务") : tr("继续任务"));
    toggle->setEnabled(preview_.has_task);
    connect(toggle, &QAction::triggered, this, [this]() {
        if (preview_.has_task) {
            emit pause_resume_requested(preview_.task_id, preview_.running);
        }
    });

    QAction* copy_link = menu.addAction(tr("复制链接"));
    copy_link->setEnabled(!preview_.url.isEmpty());
    connect(copy_link, &QAction::triggered, this, [this]() {
        QGuiApplication::clipboard()->setText(preview_.url);
    });

    QAction* open_dir = menu.addAction(tr("打开所在目录"));
    open_dir->setEnabled(!preview_.directory.isEmpty());
    connect(open_dir, &QAction::triggered, this, [this]() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(preview_.directory));
    });

    menu.addSeparator();
    menu.addAction(tr("打开主界面"), this, &SpeedFloatWidget::open_main_requested);
    QAction* compact_action = menu.addAction(
        compact_ ? tr("展开详情") : tr("收起为六边形"));
    connect(compact_action, &QAction::triggered, this, [this]() {
        setCompact(!compact_);
    });

    menu.addSeparator();
    QAction* close_action = menu.addAction(tr("关闭浮窗"));
    connect(close_action, &QAction::triggered, this,
            &SpeedFloatWidget::close_requested);

    menu.exec(event->globalPos());
}



void SpeedFloatWidget::apply_theme(ThemeType theme)
{
    theme_ = theme;
    restyle();
}

void SpeedFloatWidget::apply_family(ThemeFamily family)
{
    family_ = family;
    restyle();
}

void SpeedFloatWidget::update_stats(const Stats& stats)
{
    stats_ = stats;
    if (dock_side_) update_dock_pill_content();
    refresh_display();
}

void SpeedFloatWidget::update_task_preview(const TaskPreview& preview)
{
    preview_ = preview;
    refresh_display();
}

void SpeedFloatWidget::set_show_active_tasks(bool show)
{
    show_active_tasks_ = show;
    refresh_display();
}

void SpeedFloatWidget::set_show_total_progress(bool show)
{
    show_total_progress_ = show;
    refresh_display();
}

void SpeedFloatWidget::set_size_preset(SizePreset preset)
{
    size_preset_ = static_cast<SizePreset>(qBound(0, static_cast<int>(preset), 2));
    refresh_display();
}

void SpeedFloatWidget::set_opacity_percent(int percent)
{
    opacity_percent_ = qBound(30, percent, 100);
    setWindowOpacity(opacity_percent_ / 100.0);
}

void SpeedFloatWidget::set_click_through(bool enable)
{
    click_through_ = enable;
    if (enable) hide_hover_detail();
    if (windowHandle()) windowHandle()->setFlag(Qt::WindowTransparentForInput, enable);
    setCursor(enable ? Qt::ArrowCursor : Qt::SizeAllCursor);
}

void SpeedFloatWidget::set_hover_detail_enabled(bool enable)
{
    hover_detail_enabled_ = enable;
    if (!enable) hide_hover_detail();
}

void SpeedFloatWidget::set_edge_dock_enabled(bool enable)
{
    edge_dock_enabled_ = enable;
    if (!enable && dock_side_ != 0) {
        expand_from_dock();
    } else if (enable && isVisible()) {
        update_dock_state();
    }
}

void SpeedFloatWidget::update_task_list(const QVector<TaskDetail>& tasks)
{
    task_list_ = tasks;
    // 明细弹层正在显示时同步重建行（任务完成/新增即时反映）
    if (hover_popup_ && hover_popup_->isVisible()) show_hover_detail();
}

void SpeedFloatWidget::setCompact(bool compact)
{
    if (dock_side_ != 0) expand_from_dock();
    if (compact_ == compact && compact_button_->isVisible() == compact) return;
    if (!compact && compact_ && isVisible()) {
        compact_position_ = pos();
        restore_compact_position_ = true;
    }
    compact_ = compact;
    if (compact) compact_button_->setChecked(false);
    // The two siblings have separate size hints. The hidden surface never
    // contributes its minimum width, padding, or shadow to the active one.
    card_->setVisible(!compact);
    compact_button_->setVisible(compact);
    if (compact && restore_compact_position_) {
        move(compact_position_);
        restore_compact_position_ = false;
    }
    sync_layout_size();
    emit compact_changed(compact_);
}

void SpeedFloatWidget::refresh_display()
{
    const int preset = static_cast<int>(size_preset_);
    auto* capsule = static_cast<SpeedCapsule*>(compact_button_);
    const auto speed = format_speed(stats_.download_speed);
    capsule->set_speed(speed, preset, stats_.overall_progress);
    download_label_->setText(tr("↓ %1").arg(speed));
    upload_label_->setText(tr("↑ %1").arg(format_speed(stats_.upload_speed)));
    download_label_->setAccessibleName(tr("下载速度 %1").arg(speed));
    upload_label_->setAccessibleName(tr("上传速度 %1").arg(format_speed(stats_.upload_speed)));
    const auto active = stats_.active_tasks > 0 || stats_.upload_speed > 0;
    activity_dot_->setVisible(active);
    const double progress = stats_.overall_progress;
    progress_bar_->setVisible(show_total_progress_ && progress >= 0.0);
    if (progress >= 0) {
        const int pct = qRound(qBound(0.0, progress, 1.0) * 100.0);
        progress_bar_->setValue(pct);
        progress_bar_->setToolTip(tr("总进度 %1%").arg(pct));
    }
    open_main_button_->setText(show_active_tasks_
        ? tr("%1 个任务 · 点击展开主界面").arg(stats_.active_tasks)
        : tr("点击展开主界面"));
    open_main_button_->setToolTip(preview_.has_task ? preview_.file_name : QString());
    sync_layout_size();
}

void SpeedFloatWidget::sync_layout_size()
{
    // Always derive logical dimensions from the preset and visible rows.
    // Never reuse a native window's last physical size after a DPI change.
    const int preset = static_cast<int>(size_preset_);
    card_->setFixedWidth(kDetailWidths[preset]);
    card_->layout()->invalidate();
    card_->layout()->activate();
    layout()->invalidate();
    layout()->activate();
    if (isVisible() && !pressed_) keep_on_screen();
}

void SpeedFloatWidget::keep_on_screen()
{
    const auto center = frameGeometry().center();
    auto* screen = QGuiApplication::screenAt(pos() + QPoint(kShadowPadding, kShadowPadding));
    if (!screen) screen = QGuiApplication::screenAt(center);
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (!screen) return;
    const auto area = screen->availableGeometry();
    const QPoint next(
        qBound(area.left(), x(), qMax(area.left(), area.right() - width() + 1)),
        qBound(area.top(), y(), qMax(area.top(), area.bottom() - height() + 1)));
    if (pos() != next) move(next);
}

void SpeedFloatWidget::restyle()
{
    const auto t = tokens_for(family_, theme_);
    tokens_ = t;
    static_cast<SpeedCapsule*>(compact_button_)->set_colors(t);
    if (dock_pill_) update_dock_pill_content();
    restyle_hover_popup();
    setStyleSheet(QStringLiteral(
        "#speedFloat, #floatCompactButton { background: transparent; border: none; padding: 0; }"
        "#speedFloatCard { background: %1; border: 1px solid %2; border-radius: 10px; }"
        "#floatTitle { color: %3; font-size: 12px; font-weight: 700; }"
        "#floatDot { background: %6; border-radius: 3px; }"
        "#floatCollapseButton { color: %4; background: transparent; border: none;"
        "  font-size: 14px; padding: 0; }"
        "#floatCollapseButton:hover, #floatOpenMainButton:hover { color: %5; }"
        "#floatDownload, #floatUpload { color: %3; font-size: 13px; font-weight: 600; }"
        "#floatOpenMainButton { color: %4; background: transparent; text-align: left;"
        "  border: none; font-size: 11px; padding: 0; min-height: 16px; }"
        "#floatProgressBar { background: %7; border: none; border-radius: 2px;"
        "  min-height: 5px; max-height: 5px; }"
        "#floatProgressBar::chunk { background: %5; border-radius: 2px; }")
        .arg(t.card.name(), t.divider.name(), t.text.name(), t.text_secondary.name(),
             t.accent.name(), t.success.name(), t.track.name()));
    refresh_display();
}

void SpeedFloatWidget::start_drag(const QPoint& global)
{
    hide_hover_detail();
    // 贴边窄条被点中时先展开为完整胶囊再进入拖动（右停靠保持右缘）
    expand_from_dock();
    pressed_ = true;
    dragging_ = false;
    press_global_ = global;
    drag_offset_ = global - pos();
}

void SpeedFloatWidget::update_drag(const QPoint& global)
{
    if (!pressed_) return;
    if (!dragging_ && (global - press_global_).manhattanLength() < QApplication::startDragDistance())
        return;
    dragging_ = true;
    restore_compact_position_ = false;
    move(global - drag_offset_);
}

bool SpeedFloatWidget::finish_drag()
{
    const bool moved = dragging_;
    dragging_ = pressed_ = false;
    if (moved) {
        keep_on_screen();
        // 贴边自动收起：落点贴近屏幕边缘时收缩为窄条胶囊
        emit position_changed(pos());
        update_dock_state(true);
    }
    return moved;
}


QWidget* SpeedFloatWidget::dock_pill_widget() const
{
    return dock_pill_;
}

void SpeedFloatWidget::update_dock_pill_content()
{
    if (!dock_pill_) return;
    QString text = format_speed(stats_.download_speed);
    text.remove(QLatin1Char(' '));
    const bool active = stats_.active_tasks > 0 || stats_.upload_speed > 0;
    dock_pill_->set_data(text, active, tokens_);
}

void SpeedFloatWidget::update_dock_state(bool after_drag)
{
    // Positional hover test instead of QWidget::underMouse(): the latter is a
    // cached flag that stays stale after programmatic moves on some platforms
    // (offscreen/QPA), while the pill must follow the pointer's real location.
    const bool pointer_on_widget = frameGeometry().contains(QCursor::pos());
    const bool hover_detail = hover_popup_ && hover_popup_->isVisible() &&
                              hover_popup_->frameGeometry().contains(QCursor::pos());
    if (pressed_ || (!after_drag && (pointer_on_widget || hover_detail)) || !isVisible()) {
        return;  // do not change geometry under drag or cursor
    }
    if (!edge_dock_enabled_) {
        if (dock_side_ != 0) expand_from_dock();
        return;
    }
    auto* screen = QGuiApplication::screenAt(frameGeometry().center());
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (!screen) return;
    const auto area = screen->availableGeometry();

    int side = 0;
    // Keep the current orientation at corners until the user drags again.
    if ((!dock_side_ || dock_side_ == 1) && x() - area.left() <= kDockSnapDistance) side = 1;
    else if ((!dock_side_ || dock_side_ == 2) && area.right() - geometry().right() <= kDockSnapDistance) side = 2;
    else if ((!dock_side_ || dock_side_ == 3) && y() - area.top() <= kDockSnapDistance) side = 3;
    if (side == 0) {
        if (dock_side_ != 0) expand_from_dock();
        return;
    }

    if (side == dock_side_) return;
    hide_hover_detail();
    update_dock_pill_content();
    if (dock_side_ == 0) {
        // Record original form and geometry before docking
        pre_dock_compact_ = compact_;
        pre_dock_geometry_ = geometry();
        has_pre_dock_geometry_ = true;
    }
    dock_side_ = side;
    const QSize vertical(kDockSliverWidth, kDockSliverLength);
    const QSize pill_size = side == 3 ? vertical.transposed() : vertical;
    dock_pill_->setFixedSize(pill_size);
    const int max_x = qMax(area.left(), area.right() - pill_size.width() + 1);
    const int max_y = qMax(area.top(), area.bottom() - pill_size.height() + 1);
    const QPoint target = side == 3
        ? QPoint(qBound(area.left(), x() + (width() - pill_size.width()) / 2, max_x), area.top())
        : QPoint(side == 1 ? area.left() : max_x, qBound(area.top(), y(), max_y));
    // 松手后窄条可能出现在指针下方，布局产生的 Enter 不能立即撤销停靠。
    wait_for_dock_leave_ = after_drag && QRect(target, pill_size).contains(QCursor::pos());

    if (compact_button_) compact_button_->hide();
    if (card_) card_->hide();
    layout()->setContentsMargins(0, 0, 0, 0);
    dock_pill_->show();
    layout()->activate();
    move(target);
}

void SpeedFloatWidget::expand_from_dock()
{
    if (dock_side_ == 0) return;
    dock_side_ = 0;
    wait_for_dock_leave_ = false;
    const bool pre_compact = pre_dock_compact_;
    const QRect pre_geom = pre_dock_geometry_;
    const bool have_geom = has_pre_dock_geometry_;
    has_pre_dock_geometry_ = false;

    if (dock_pill_) dock_pill_->hide();
    layout()->setContentsMargins(kShadowPadding, kShadowPadding, kShadowPadding, kShadowPadding);
    compact_ = pre_compact;
    if (card_) card_->setVisible(!pre_compact);
    if (compact_button_) compact_button_->setVisible(pre_compact);
    if (layout()) layout()->activate();
    adjustSize();
    if (have_geom) {
        resize(pre_geom.size());
        move(pre_geom.topLeft());
    } else {
        refresh_display();
    }
}

void SpeedFloatWidget::show_hover_detail()
{
    if (!hover_detail_enabled_ || click_through_ || pressed_ || dock_side_) return;
    if (!hover_popup_) {
        hover_popup_ = new QWidget(this, Qt::Tool | Qt::FramelessWindowHint |
                                         Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus);
        hover_popup_->setAttribute(Qt::WA_ShowWithoutActivating);
        hover_popup_->setAttribute(Qt::WA_TranslucentBackground);
        hover_popup_->installEventFilter(this);
        hover_popup_->setObjectName("speedFloatHoverPopup");
        auto* outer = new QVBoxLayout(hover_popup_);
        outer->setContentsMargins(0, 0, 0, 0);
        auto* card = new QFrame(hover_popup_);
        card->setObjectName("speedFloatCard");
        outer->addWidget(card);
        hover_rows_ = new QVBoxLayout(card);
        hover_rows_->setContentsMargins(12, 8, 12, 9);
        hover_rows_->setSpacing(6);
        restyle_hover_popup();
    }
    // 重建任务行（最多 kHoverDetailMaxTasks 条：文件名 + 进度条 + 速度）
    QLayoutItem* item;
    while ((item = hover_rows_->takeAt(0)) != nullptr) {
        delete item->widget();
        delete item;
    }
    const int count = qMin(task_list_.size(), kHoverDetailMaxTasks);
    QFontMetrics metrics(font());
    const int row_width = kDetailWidths[static_cast<int>(size_preset_)] - 24;
    hover_popup_->setFixedWidth(row_width + 24);
    if (count == 0) {
        auto* empty = new QLabel(tr("暂无下载中的任务"));
        empty->setObjectName("floatDownload");
        hover_rows_->addWidget(empty);
    }
    for (int i = 0; i < count; ++i) {
        const auto& task = task_list_.at(i);
        auto* row_widget = new QWidget;
        auto* row = new QVBoxLayout(row_widget);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(2);
        auto* top = new QHBoxLayout;
        auto* name = new QLabel(
            metrics.elidedText(task.file_name.isEmpty() ? tr("未命名下载") : task.file_name,
                               Qt::ElideMiddle, row_width - 90), row_widget);
        name->setObjectName("floatDownload");
        top->addWidget(name, 1);
        // Prototype prints "57% . 10.7 MB/s" on the row's right side.
        auto* speed = new QLabel(
            QStringLiteral("%1% · %2")
                .arg(qRound(qBound(0.0, task.progress, 1.0) * 100.0))
                .arg(format_speed(task.speed)),
            row_widget);
        speed->setObjectName("floatUpload");
        top->addWidget(speed);
        row->addLayout(top);
        auto* bar = new QProgressBar(row_widget);
        bar->setObjectName("floatProgressBar");
        bar->setRange(0, 100);
        bar->setTextVisible(false);
        bar->setFixedHeight(4);
        bar->setValue(qRound(qBound(0.0, task.progress, 1.0) * 100.0));
        row->addWidget(bar);
        hover_rows_->addWidget(row_widget);
    }
    // Bottom divider and the aggregate row (total speed . active tasks).
    auto* divider = new QFrame(hover_popup_);
    divider->setObjectName("floatHoverDivider");
    divider->setFixedHeight(1);
    hover_rows_->addWidget(divider);
    std::uint64_t total_speed = 0;
    for (const auto& task : task_list_) total_speed += task.speed;
    auto* total = new QLabel(
        tr("合计 %1 · %2 个下载中任务")
            .arg(format_speed(total_speed))
            .arg(task_list_.size()),
        hover_popup_);
    total->setObjectName("floatHoverTotal");
    hover_rows_->addWidget(total);
    if (task_list_.size() > kHoverDetailMaxTasks) {
        auto* more = new QLabel(tr("… 另 %1 个任务").arg(task_list_.size() - kHoverDetailMaxTasks),
                                hover_popup_);
        more->setObjectName("floatHoverMore");
        hover_rows_->addWidget(more);
    }
    hover_popup_->layout()->activate();
    hover_popup_->adjustSize();
    // 弹层贴胶囊下缘（或上缘——贴近屏幕底部时翻转到上方）
    auto* screen = QGuiApplication::screenAt(frameGeometry().center());
    const auto area = screen ? screen->availableGeometry()
                             : QGuiApplication::primaryScreen()->availableGeometry();
    QPoint anchor = mapToGlobal(QPoint(0, height() + 2));
    if (anchor.y() + hover_popup_->height() > area.bottom()) {
        anchor = mapToGlobal(QPoint(0, -hover_popup_->height() - 2));
    }
    const int px = qBound(area.left(), anchor.x(),
                          qMax(area.left(), area.right() - hover_popup_->width() + 1));
    hover_popup_->move(px, qBound(area.top(), anchor.y(),
                                  qMax(area.top(), area.bottom() - hover_popup_->height() + 1)));
    hover_popup_->show();
}

void SpeedFloatWidget::hide_hover_detail()
{
    if (hover_popup_) hover_popup_->hide();
}

void SpeedFloatWidget::restyle_hover_popup()
{
    if (!hover_popup_) return;
    hover_popup_->setStyleSheet(QStringLiteral(
        "#speedFloatHoverPopup { background: transparent; }"
        "#speedFloatCard { background: %1; border: 1px solid %2; border-radius: 10px; }"
        "#floatDownload, #floatUpload { color: %3; font-size: 12px; font-weight: 600; }"
        "#floatHoverMore { color: %4; font-size: 11px; }"
        "#floatHoverTotal { color: %4; font-size: 11px; }"
        "#floatHoverDivider { background: %2; border: none; }"
        "#floatProgressBar { background: %5; border: none; border-radius: 2px;"
        "  min-height: 4px; max-height: 4px; }"
        "#floatProgressBar::chunk { background: %6; border-radius: 2px; }")
        .arg(tokens_.card.name(), tokens_.divider.name(), tokens_.text.name(),
             tokens_.text_secondary.name(), tokens_.track.name(),
             tokens_.accent.name()));
}

bool SpeedFloatWidget::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == hover_popup_ && event->type() == QEvent::Leave) schedule_hover_leave();
    if (event->type() == QEvent::ToolTip && hover_popup_ && hover_popup_->isVisible()) return true;
    if (watched == dock_pill_ && dock_pill_) {
        if ((event->type() == QEvent::Enter && !wait_for_dock_leave_) ||
            event->type() == QEvent::MouseButtonPress) {
            expand_from_dock();
            show_hover_detail();
            return true;
        }
    }
    if ((watched == card_ || watched == compact_button_) && event->type() == QEvent::Enter) {
        show_hover_detail();
    }
    if (watched == compact_button_) {
        if (event->type() == QEvent::MouseButtonPress) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton) start_drag(mouse->globalPosition().toPoint());
        } else if (event->type() == QEvent::MouseMove && pressed_) {
            update_drag(static_cast<QMouseEvent*>(event)->globalPosition().toPoint());
            if (dragging_) {
                compact_button_->setDown(false);
                return true;
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton && finish_drag()) {
                compact_button_->setDown(false);
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void SpeedFloatWidget::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        start_drag(event->globalPosition().toPoint());
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void SpeedFloatWidget::mouseMoveEvent(QMouseEvent* event)
{
    if (pressed_) {
        update_drag(event->globalPosition().toPoint());
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void SpeedFloatWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && pressed_) {
        finish_drag();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void SpeedFloatWidget::enterEvent(QEnterEvent* event)
{
    QWidget::enterEvent(event);
    // A queued Enter can still refer to the full window before it shrank.
    if (wait_for_dock_leave_ || (dock_side_ && !frameGeometry().contains(QCursor::pos()))) return;
    // 贴边窄条悬停展开为完整胶囊；随后按设置弹出任务明细
    expand_from_dock();
    show_hover_detail();
}

void SpeedFloatWidget::leaveEvent(QEvent* event)
{
    QWidget::leaveEvent(event);
    wait_for_dock_leave_ = false;
    schedule_hover_leave();
}

void SpeedFloatWidget::schedule_hover_leave()
{
    // Allow crossing the gap between the speed window and its detail popup.
    QTimer::singleShot(250, this, [this] {
        const QPoint cursor = QCursor::pos();
        if (pressed_ || frameGeometry().contains(cursor)) return;
        if (hover_popup_ && hover_popup_->isVisible() && hover_popup_->frameGeometry().contains(cursor)) return;
        hide_hover_detail();
        update_dock_state();
    });
}

void SpeedFloatWidget::hideEvent(QHideEvent* event)
{
    hide_hover_detail();
    QWidget::hideEvent(event);
}

void SpeedFloatWidget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (windowHandle()) {
        windowHandle()->setFlag(Qt::WindowTransparentForInput, click_through_);
        connect(windowHandle(), &QWindow::screenChanged, this,
                &SpeedFloatWidget::sync_layout_size,
                Qt::ConnectionType(Qt::QueuedConnection | Qt::UniqueConnection));
    }
    sync_layout_size();
    // 恢复上次的贴边位（位置由宿主在启动时还原，此处补停靠形态）
    QTimer::singleShot(0, this, [this] { update_dock_state(); });
}

} // namespace falcon::desktop
