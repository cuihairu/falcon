/**
 * @file speed_float_widget.cpp
 * @brief 悬浮速度窗实现(紧凑横条,布局约束替代画布手算)
 *
 * B22 根因修复:旧实现全部文本由 QPainter 按基线手算定位(速度基线 +
 * descent + 4px gap 排副行,漏算副行字体 ascent → 副行文字上浮 ~13px
 * 与速度行叠字),字体度量/翻译文案变长时无布局约束必然挤压。新实现
 * 速度与任务数放进 QHBoxLayout 两格、进度条独立一行——QLayout 的
 * 单元格互斥占据,结构性消灭叠字;任何档位宽度下都不重叠。
 *
 * @author Falcon Team
 * @date 2026-10-04
 */

#include "widgets/speed_float_widget.hpp"

#include <QAction>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QProgressBar>
#include <QPainter>
#include <QPushButton>
#include <QShowEvent>
#include <QSvgRenderer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>

#include "utils/elevation.hpp"
#include "utils/theme_tokens.hpp"

namespace falcon::desktop {

namespace {

// 三档宽度(高度由布局按内容决定,紧凑横条)
constexpr int kPresetWidths[] = {260, 320, 380};
constexpr int kLabelSpacing = 12;

// 弹层阴影(原型 --shadow-pop "0 12px 40px")的窗内余量:QGraphics 阴影
// 以模糊半径+位移向四周出血,窗体必须比卡片大出整段尾影,否则阴影在
// 窗缘被硬切。上下左右各留 blur(40),下边再加位移(12)。
constexpr QMargins kShadowMargins{40, 28, 40, 52};

QString elide_for_width(const QString& text, const QFontMetrics& fm, int width)
{
    if (text.isEmpty()) {
        return text;
    }
    return fm.elidedText(text, Qt::ElideMiddle, qMax(16, width));
}

QIcon compact_mark_icon(const ThemeTokens& tokens)
{
    const QByteArray svg = QStringLiteral(
        "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 46 52'>"
        "<defs><linearGradient id='g' x1='0' y1='0' x2='1' y2='1'>"
        "<stop stop-color='%1'/><stop offset='1' stop-color='%2'/>"
        "</linearGradient></defs>"
        "<path fill='url(#g)' d='M11.5 1.6h23L46 26 34.5 50.4h-23L0 26z'/>"
        "<g transform='translate(7.5 8) scale(.97)'>"
        "<path fill='#fff' d='M16 3.4c3.6 3.2 5.3 8.1 4.6 13.3l-2.1 4.2h-5L11.4 16.7C10.7 11.5 12.4 6.6 16 3.4Z'/>"
        "<circle cx='16' cy='12' r='2.4' fill='%3'/>"
        "<path fill='#fff' d='M11.5 17.2 8.2 20.4l4.2-.9M20.5 17.2l3.3 3.2-4.2-.9M13.4 21.4l2.6 5 2.6-5Z' opacity='.9'/>"
        "</g></svg>")
        .arg(tokens.accent.name(), tokens.accent_soft.name(), tokens.accent.name())
        .toUtf8();
    QSvgRenderer renderer(svg);
    QPixmap pixmap(46, 52);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    renderer.render(&painter);
    return QIcon(pixmap);
}

} // namespace

SpeedFloatWidget::SpeedFloatWidget(QWidget* parent)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint
                          | Qt::WindowStaysOnTopHint)
{
    // WA_TranslucentBackground + 不透明卡片子件(2026-12-05 探针实证:
    // 透明窗体自身绘 QSS 底确实不落盘,但把底色挪到子件 QFrame 上后
    // QWidget::grab 渲染路径完整落盘——角部 alpha=0、卡片实底、弹层
    // 阴影正常合成;无合成器的 Xvfb 屏上透明区显示为黑,真桌面由窗口
    // 管理器透出下层内容)。窗体只当透明影子画布,卡片本体是子件
    // card_,弹层阴影(原型 --shadow-pop)挂在 card_ 上随全局
    // apply_stylesheet → elevation::sync_all 换色。
    setAttribute(Qt::WA_TranslucentBackground);
    setObjectName("speedFloat");

    setWindowOpacity(opacity_percent_ / 100.0);
    setCursor(Qt::SizeAllCursor);
    setToolTip(tr("拖动移动位置 · 右键更多操作"));

    setup_ui();
    setCompact(compact_);
    set_size_preset(size_preset_);
    restyle();
}

SpeedFloatWidget::~SpeedFloatWidget() = default;

QString SpeedFloatWidget::format_speed(std::uint64_t bytes_per_second)
{
    const char* units[] = {"B/s", "KB/s", "MB/s", "GB/s"};
    int unit = 0;
    double speed = static_cast<double>(bytes_per_second);
    while (speed >= 1024.0 && unit < 3) {
        speed /= 1024.0;
        ++unit;
    }
    return QString("%1 %2").arg(speed, 0, 'f', 1).arg(QLatin1String(units[unit]));
}

void SpeedFloatWidget::setup_ui()
{
    // 窗体布局只承载透明出血(弹层阴影画布);卡片本体是子件 card_,
    // 既有三行内容全部挂进卡片布局(单元格互斥的 B22 结构不变)。
    auto* canvas = new QVBoxLayout(this);
    // 窗口始终使用卡片的逻辑尺寸，跨屏时不沿用系统缩放后的窗口高度。
    canvas->setSizeConstraint(QLayout::SetFixedSize);
    canvas->setContentsMargins(kShadowMargins);
    canvas->setSpacing(0);

    card_ = new QFrame(this);
    card_->setObjectName("speedFloatCard");
    canvas->addWidget(card_);
    // 弹层级阴影(原型 --shadow-pop 0/12/40);颜色取 apply 时刻的
    // 全局 token,主题切换由 apply_stylesheet → sync_all 统一重涂。
    elevation::apply(card_, elevation::Level::Popover);

    auto* root = new QVBoxLayout(card_);
    root->setContentsMargins(12, 8, 12, 9);
    root->setSpacing(5);

    // 行 1:文件名(省略) + 暂停/继续钮
    auto* top_row = new QHBoxLayout();
    top_row->setSpacing(8);
    name_label_ = new QLabel(card_);
    name_label_->setObjectName("floatFileName");
    name_label_->setTextInteractionFlags(Qt::NoTextInteraction);
    top_row->addWidget(name_label_, /*stretch=*/1);

    collapse_button_ = new QToolButton(card_);
    collapse_button_->setObjectName("floatCollapseButton");
    collapse_button_->setAutoRaise(true);
    collapse_button_->setText(QStringLiteral("−"));
    collapse_button_->setToolTip(tr("收起为速度胶囊"));
    connect(collapse_button_, &QToolButton::clicked, this,
            [this]() { setCompact(true); });
    top_row->addWidget(collapse_button_);

    pause_button_ = new QToolButton(card_);
    pause_button_->setObjectName("floatPauseButton");
    pause_button_->setAutoRaise(true);
    pause_button_->setEnabled(false);
    connect(pause_button_, &QToolButton::clicked, this, [this]() {
        if (preview_.has_task) {
            emit pause_resume_requested(preview_.task_id, preview_.running);
        }
    });
    top_row->addWidget(pause_button_);
    root->addLayout(top_row);

    // 行 2:进度条 + 百分比
    auto* progress_row = new QHBoxLayout();
    progress_row->setSpacing(8);
    progress_bar_ = new QProgressBar(card_);
    progress_bar_->setObjectName("floatProgressBar");
    progress_bar_->setRange(0, 100);
    progress_bar_->setTextVisible(false);
    progress_row->addWidget(progress_bar_, /*stretch=*/1);

    percent_label_ = new QLabel(card_);
    percent_label_->setObjectName("floatPercentLabel");
    percent_label_->setFixedWidth(36);
    percent_label_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    progress_row->addWidget(percent_label_);
    root->addLayout(progress_row);

    // 行 3:速度 | 任务数 —— 两个独立单元格(B22 分格,永不叠字)
    auto* meta_row = new QHBoxLayout();
    meta_row->setSpacing(kLabelSpacing);
    speed_label_ = new QLabel(card_);
    speed_label_->setObjectName("floatMetaLabel");
    meta_row->addWidget(speed_label_);

    compact_button_ = new QToolButton(card_);
    compact_button_->setObjectName("floatCompactButton");
    compact_button_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    compact_button_->setIconSize(QSize(30, 34));
    compact_button_->setToolTip(tr("展开下载详情"));
    connect(compact_button_, &QToolButton::clicked, this,
            [this]() { setCompact(false); });
    meta_row->insertWidget(0, compact_button_);

    meta_row->addStretch();

    task_count_label_ = new QLabel(card_);
    task_count_label_->setObjectName("floatMetaLabel");
    meta_row->addWidget(task_count_label_);
    root->addLayout(meta_row);

    open_main_button_ = new QPushButton(tr("点击展开主界面查看任务详情"), card_);
    open_main_button_->setObjectName("floatOpenMainButton");
    open_main_button_->setFlat(true);
    open_main_button_->setCursor(Qt::PointingHandCursor);
    connect(open_main_button_, &QPushButton::clicked, this,
            &SpeedFloatWidget::open_main_requested);
    root->addWidget(open_main_button_);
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

void SpeedFloatWidget::sync_layout_size()
{
    card_->layout()->invalidate();
    card_->layout()->activate();
    layout()->invalidate();
    layout()->activate();
    refresh_name_elide();
}

void SpeedFloatWidget::set_size_preset(SizePreset preset)
{
    size_preset_ = preset;
    card_->setFixedWidth(kPresetWidths[qBound(0, static_cast<int>(preset), 2)]);
    sync_layout_size();
}

void SpeedFloatWidget::set_opacity_percent(int percent)
{
    opacity_percent_ = qBound(30, percent, 100);
    setWindowOpacity(opacity_percent_ / 100.0);
}

void SpeedFloatWidget::set_click_through(bool enable)
{
    click_through_ = enable;
    // windowHandle 在 show 之后才有;showEvent 兜底 reapplies
    if (windowHandle()) {
        windowHandle()->setFlag(Qt::WindowTransparentForInput, enable);
    }
    setCursor(enable ? Qt::ArrowCursor : Qt::SizeAllCursor);
}

void SpeedFloatWidget::setCompact(bool compact)
{
    compact_ = compact;
    // 胶囊态：只保留速度标签，其余控件隐藏；布局自动收缩，窗口按内容重算高度。
    // 详情态：恢复所有控件（各自显示开关仍由 show_active_tasks_ 等控制）。
    if (name_label_) name_label_->setVisible(!compact);
    if (collapse_button_) collapse_button_->setVisible(!compact);
    if (compact_button_) compact_button_->setVisible(compact);
    if (speed_label_) speed_label_->setVisible(!compact);
    if (open_main_button_) open_main_button_->setVisible(!compact);
    if (pause_button_) pause_button_->setVisible(!compact && preview_.has_task);
    if (progress_bar_) progress_bar_->setVisible(!compact && show_total_progress_);
    if (percent_label_) percent_label_->setVisible(!compact && show_total_progress_);
    if (task_count_label_) task_count_label_->setVisible(!compact && show_active_tasks_);
    refresh_display();
    sync_layout_size();
}

void SpeedFloatWidget::refresh_display()
{
    // 标题行:预览任务文件名(省略),无任务显示占位
    if (preview_.has_task) {
        name_label_->setToolTip(preview_.file_name);
        pause_button_->setEnabled(true);
        pause_button_->setText(preview_.running ? tr("暂停") : tr("继续"));
        pause_button_->setToolTip(preview_.running ? tr("暂停该任务")
                                                   : tr("继续该任务"));
    } else {
        name_label_->setToolTip(QString());
        pause_button_->setEnabled(false);
        pause_button_->setText(tr("暂停"));
        pause_button_->setToolTip(tr("暂无活动任务"));
    }
    refresh_name_elide();

    // 进度行:优先预览任务进度,无任务回落全局总进度
    double progress = preview_.has_task
        ? preview_.progress
        : stats_.overall_progress;
    const bool has_progress = preview_.has_task || progress >= 0.0;
    const bool show_progress = !compact_ && show_total_progress_ && has_progress;
    progress_bar_->setVisible(show_progress);
    percent_label_->setVisible(show_progress);
    if (has_progress) {
        const int pct = qRound(qBound(0.0, progress, 1.0) * 100.0);
        progress_bar_->setValue(pct);
        percent_label_->setText(QString("%1%").arg(pct));
    }

    // 元信息行:速度 | 任务数(两格,各自独立布局约束)
    speed_label_->setText(tr("⬇ %1").arg(format_speed(stats_.download_speed)));
    compact_button_->setText(tr("↑ %1").arg(format_speed(stats_.download_speed)));
    task_count_label_->setText(tr("%1 个任务").arg(stats_.active_tasks));
    task_count_label_->setVisible(!compact_ && show_active_tasks_);
    // 详情态下文件名/暂停钮随任务存在性恢复（setCompact(true) 时已隐藏）
    if (!compact_) {
        name_label_->setVisible(true);
        pause_button_->setVisible(preview_.has_task);
    }
}

void SpeedFloatWidget::refresh_name_elide()
{
    const QString text = preview_.has_task
        ? preview_.file_name
        : tr("暂无下载任务");
    // 预留右侧按钮宽度(按钮文本 暂停/继续 同字号)
    const int reserved = pause_button_->sizeHint().width() + 8;
    const QFontMetrics fm(name_label_->font());
    name_label_->setText(elide_for_width(
        text, fm, qMax(24, name_label_->width() - reserved)));
}

void SpeedFloatWidget::restyle()
{
    // 家族×主题双参取色(家族切换经 apply_family 重进此处,与 apply_theme 对称)
    const ThemeTokens t = tokens_for(family_, theme_);
    if (compact_button_) {
        compact_button_->setIcon(compact_mark_icon(t));
    }
    // 局部样式表(悬浮窗不进全局 QSS);色值全部取自家族×主题 token 表。
    // 窗体自身透明(影子画布),卡片底/描边/圆角画在子件 speedFloatCard 上
    setStyleSheet(QStringLiteral(
        "#speedFloat { background: transparent; border: none; }"
        "#speedFloatCard { background: %1; border: 1px solid %2;"
        "  border-radius: 10px; }"
        "#floatFileName { color: %3; font-size: 12px; font-weight: 600;"
        "  background: transparent; border: none; }"
        "#floatMetaLabel { color: %4; font-size: 11px;"
        "  background: transparent; border: none; }"
        "#floatPercentLabel { color: %3; font-size: 11px;"
        "  background: transparent; border: none; }"
        "#floatPauseButton { color: %3; background: transparent;"
        "  border: 1px solid %2; border-radius: 6px;"
        "  padding: 1px 10px; font-size: 11px; }"
        "#floatPauseButton:hover:enabled { color: %5; border-color: %5; }"
        "#floatPauseButton:disabled { color: %6; border-color: %2; }"
        "#floatCollapseButton { color: %4; background: transparent;"
        "  border: none; font-size: 18px; padding: 0 5px; }"
        "#floatCollapseButton:hover { color: %5; }"
        "#floatCompactButton { color: %3; background: transparent;"
        "  border: none; border-radius: 10px; padding: 2px 8px;"
        "  font-size: 12px; font-weight: 600; }"
        "#floatCompactButton:hover { background: %2; }"
        "#floatOpenMainButton { color: %4; background: transparent;"
        "  border: none; font-size: 11px; padding: 2px; }"
        "#floatOpenMainButton:hover { color: %5; }"
        "#floatProgressBar { background: %7; border: none;"
        "  border-radius: 3px; min-height: 6px; max-height: 6px; }"
        "#floatProgressBar::chunk { background: %5; border-radius: 3px; }")
        .arg(t.card.name(), t.divider.name(), t.text.name(),
             t.text_secondary.name(), t.accent.name(),
             t.text_disabled.name(),
             t.divider.name()));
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

    // 原型 ui-next 屏24：胶囊/详情两态切换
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

void SpeedFloatWidget::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        dragging_ = true;
        drag_offset_ = event->globalPosition().toPoint() - pos();
    }
    QWidget::mousePressEvent(event);
}

void SpeedFloatWidget::mouseMoveEvent(QMouseEvent* event)
{
    if (dragging_) {
        move(event->globalPosition().toPoint() - drag_offset_);
    }
    QWidget::mouseMoveEvent(event);
}

void SpeedFloatWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (dragging_ && event->button() == Qt::LeftButton) {
        dragging_ = false;
        emit position_changed(pos());
    }
    QWidget::mouseReleaseEvent(event);
}

void SpeedFloatWidget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    refresh_name_elide();
}

void SpeedFloatWidget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (windowHandle()) {
        windowHandle()->setFlag(Qt::WindowTransparentForInput, click_through_);
        // 等 Qt 完成目标屏幕的 DPI 与字体更新后再计算布局。
        connect(windowHandle(), &QWindow::screenChanged, this,
                &SpeedFloatWidget::sync_layout_size,
                Qt::ConnectionType(Qt::QueuedConnection | Qt::UniqueConnection));
    }
    sync_layout_size();
}

} // namespace falcon::desktop
