#include "widgets/speed_float_widget.hpp"

#include "utils/theme_tokens.hpp"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QShowEvent>
#include <QSvgRenderer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>

namespace falcon::desktop {
namespace {

constexpr int kDetailWidths[] = {240, 280, 320};
constexpr int kCapsuleHeights[] = {52, 60, 68};
constexpr int kShadowPadding = 12;

// The capsule is a complete button. Its background follows the hexagon and
// the small pill only. The transparent space around them stays unpainted.
class SpeedCapsule final : public QToolButton {
public:
    explicit SpeedCapsule(QWidget* parent) : QToolButton(parent)
    {
        setObjectName("floatCompactButton");
        setCursor(Qt::PointingHandCursor);
        setToolTip(tr("点击展开详情，拖动移动位置"));
        setAutoRaise(true);
    }

    void set_colors(const ThemeTokens& colors)
    {
        colors_ = colors;
        // Use the same vector silhouette and coordinates as .fs-hex.
        const auto svg = QStringLiteral(
            "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 32 32'>"
            "<path fill='#fff' d='M16 3.4c3.6 3.2 5.3 8.1 4.6 13.3l-2.1 4.2h-5L11.4 16.7C10.7 11.5 12.4 6.6 16 3.4Z'/>"
            "<circle cx='16' cy='12' r='2.4' fill='%1'/>"
            "<path fill='#fff' d='M11.5 17.2 8.2 20.4l4.2-.9M20.5 17.2l3.3 3.2-4.2-.9M13.4 21.4l2.6 5 2.6-5Z' opacity='.85'/>"
            "</svg>").arg(colors.accent.name());
        rocket_.load(svg.toUtf8());
        update();
    }

    void set_speed(const QString& speed, int preset)
    {
        number_ = speed.section(' ', 0, 0);
        unit_ = speed.section(' ', 1);
        setAccessibleName(tr("下载速度 %1，点击展开详情").arg(speed));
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
        setFixedSize(qCeil(qMax(130.0, 78.0 + text_width) * scale_), height);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(scale_, scale_);
        const qreal end = width() / scale_ - 1;
        const auto accent = isDown() ? colors_.accent_pressed :
                            underMouse() ? colors_.accent_hover : colors_.accent;
        p.setBrush(colors_.card);
        p.setPen(QPen(accent, 1.3));
        p.drawRoundedRect(QRectF(41.5, 11.5, end - 41.5, 29), 7, 7);

        QLinearGradient wash(9, 0, 37, 52);
        wash.setColorAt(0, accent);
        wash.setColorAt(1, colors_.accent_soft);
        p.setPen(Qt::NoPen);
        p.setBrush(wash);
        p.drawPolygon(QPolygonF{{11.5, 1.56}, {34.5, 1.56}, {46, 26},
                                {34.5, 50.44}, {11.5, 50.44}, {0, 26}});
        rocket_.render(&p, QRectF(8, 11, 30, 30));

        p.setPen(accent);
        p.setFont(number_font_);
        const qreal x = 52;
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
    QSvgRenderer rocket_;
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
    connect(compact_button_, &QToolButton::clicked, this, [this] { setCompact(false); });
    canvas->addWidget(compact_button_);

    card_ = new QFrame(this);
    card_->setObjectName("speedFloatCard");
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
    collapse->setToolTip(tr("收起为速度胶囊"));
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
        compact_ ? tr("展开详情") : tr("收起为胶囊"));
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
    if (windowHandle()) windowHandle()->setFlag(Qt::WindowTransparentForInput, enable);
    setCursor(enable ? Qt::ArrowCursor : Qt::SizeAllCursor);
}

void SpeedFloatWidget::setCompact(bool compact)
{
    if (!compact && compact_ && isVisible()) {
        compact_position_ = pos();
        restore_compact_position_ = true;
    }
    compact_ = compact;
    // The two siblings have separate size hints. The hidden surface never
    // contributes its minimum width, padding, or shadow to the active one.
    card_->setVisible(!compact);
    compact_button_->setVisible(compact);
    if (compact && restore_compact_position_) {
        move(compact_position_);
        restore_compact_position_ = false;
    }
    sync_layout_size();
}

void SpeedFloatWidget::refresh_display()
{
    const int preset = static_cast<int>(size_preset_);
    auto* capsule = static_cast<SpeedCapsule*>(compact_button_);
    const auto speed = format_speed(stats_.download_speed);
    capsule->set_speed(speed, preset);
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
    static_cast<SpeedCapsule*>(compact_button_)->set_colors(t);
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
        emit position_changed(pos());
    }
    return moved;
}

bool SpeedFloatWidget::eventFilter(QObject* watched, QEvent* event)
{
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
}

} // namespace falcon::desktop
