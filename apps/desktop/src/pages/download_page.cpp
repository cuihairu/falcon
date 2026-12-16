/**
 * @file download_page.cpp
 * @brief Download Page Implementation (Xunlei-style)
 * @author Falcon Team
 * @date 2026-04-15
 */

#include "download_page.hpp"
#include "services/task_order.hpp"
#include "services/task_visibility.hpp"
#include "utils/icon_utils.hpp"
#include "utils/elevation.hpp"
#include "utils/status_style.hpp"
#include "widgets/task_table_widget.hpp"

#include <QButtonGroup>
#include <QHeaderView>
#include <QProgressBar>
#include <QStyle>
#include <QMenu>
#include <QAction>
#include <QDesktopServices>
#include <QApplication>
#include <QClipboard>
#include <QScrollArea>
#include <QScrollBar>
#include <QFrame>
#include <QFileInfo>
#include <QUrl>
#include <QSet>
#include <QStringList>
#include <QSettings>
#include <QMessageBox>
#include <QPushButton>
#include <QShortcut>
#include <QToolButton>
#include <algorithm>
#include <functional>
#include <limits>

namespace falcon::desktop {

namespace {
constexpr int kRowHeight = 46;
constexpr int kSummaryCardWidth = 140;
// 紧凑横条标准（用户 bug 反馈）：hero 与统计卡固定高度，纵向空白不随窗口拉伸
constexpr int kHeroHeight = 80;
constexpr int kSummaryCardHeight = 78;
// 空态卡最小展示高度（用户 bug 反馈：自然高度 ~90px 塌缩挤压，给足 ≥200px）
constexpr int kEmptyStateMinHeight = 232;

// 表格列索引（与 create_task_table 的表头顺序对齐）：
// 下载中视图隐藏「做种」（本视图恒空），已完成视图隐藏「进度」「速度」「状态」
// （恒 100%/—/已完成，见 update_column_visibility）
// 追加列 kColExtra：下载中显示「来源」（URL 派生域名），已完成显示「保存位置」，
// 列名与内容随视图切换；追加在末尾保证原 0-6 列索引不变，拖拽/右键/持久化不受影响。
constexpr int kColFilename = 0;
constexpr int kColProgress = 1;
constexpr int kColSize = 2;
constexpr int kColSpeed = 3;
constexpr int kColStatus = 4;
constexpr int kColSeed = 5;
constexpr int kColAction = 6;
constexpr int kColExtra = 7;
// 追加列 kColNodes（todo UI-DL-004）：协议层节点计数（种子/连接），
// 仅 BT 等多源协议有值——单源协议恒空值；继续追加在末尾保索引稳定
constexpr int kColNodes = 8;

} // namespace


DownloadPage::DownloadPage(QWidget* parent)
    : QWidget(parent)
    , view_mode_(DownloadViewMode::Downloading)
    , header_layout_(nullptr)
    , new_task_button_(nullptr)
    , more_button_(nullptr)
    , task_table_(nullptr)
    // 默认卡片视图（B15：首次/无记录进卡片；手动切换经 QSettings 记忆）
    , display_style_(TaskDisplayStyle::Grid)
    , grid_container_(nullptr)
    , grid_scroll_area_(nullptr)
    , grid_widget_(nullptr)
    , grid_layout_(nullptr)
{
    setup_ui();
}

DownloadPage::~DownloadPage() = default;

void DownloadPage::setup_ui()
{
    auto* main_layout = new QVBoxLayout(this);
    main_layout->setContentsMargins(24, 22, 24, 24);
    main_layout->setSpacing(14);

    create_hero_section();

    create_summary_cards();

    create_header_bar();
    main_layout->addLayout(header_layout_);

    create_empty_state();
    create_task_table();
    create_task_grid();
    install_task_shortcuts();

    // 内容区三页栈（空态/表格/网格）：三态恒占同一 stretch=1 区域，
    // 有无任务页面占用体积一致——空态卡片填满内容区，避免卡片过短；
    // 表格 stretch=1，任务出现/清空时内容区高度不跳变。
    // 表格/网格页必须由 stack 全高承载：无 stretch 时 QScrollArea
    // 初始 sizeHint 近 0，网格视口被压扁卡片裁剪（2026-09-17 教训）
    content_stack_ = new QStackedWidget(this);
    empty_page_ = new QWidget(content_stack_);
    auto* empty_layout = new QVBoxLayout(empty_page_);
    empty_layout->setContentsMargins(0, 0, 0, 0);
    empty_layout->addWidget(empty_state_widget_, 1);
    content_stack_->addWidget(empty_page_);
    table_page_ = new QWidget(content_stack_);
    auto* table_layout = new QVBoxLayout(table_page_);
    table_layout->setContentsMargins(0, 0, 0, 0);
    table_layout->setSpacing(0);
    table_layout->addWidget(task_table_, 1);
    table_layout->addStretch(0);
    content_stack_->addWidget(table_page_);
    content_stack_->addWidget(grid_container_);
    main_layout->addWidget(content_stack_, 1);

    update_empty_state();
}

void DownloadPage::create_hero_section()
{
    auto* hero_container = new QWidget(this);
    hero_container->setObjectName("downloadHero");
    // 紧凑横条：固定高度，禁止被布局纵向拉伸（用户 bug 反馈）
    hero_container->setFixedHeight(kHeroHeight);
    elevation::apply(hero_container, elevation::Level::Card);

    auto* hero_layout = new QHBoxLayout(hero_container);
    hero_layout->setContentsMargins(18, 16, 18, 16);
    hero_layout->setSpacing(14);

    auto* text_layout = new QVBoxLayout();
    text_layout->setSpacing(2);

    hero_title_label_ = new QLabel(tr("下载中"), hero_container);
    hero_title_label_->setObjectName("heroTitle");
    text_layout->addWidget(hero_title_label_);

    // Keep the initial hero copy aligned with the ui-next downloading screen;
    // update_header_for_mode() is only called after the selected view changes.
    hero_description_label_ = new QLabel(tr("优先关注活跃任务、速度与剩余进度。"), hero_container);
    hero_description_label_->setObjectName("heroDescription");
    text_layout->addWidget(hero_description_label_);

    hero_layout->addLayout(text_layout, 1);

    new_task_button_ = new QPushButton(tr("新建下载"), hero_container);
    new_task_button_->setObjectName("primaryButton");
    new_task_button_->setIcon(icons::themed(icons::Id::Plus, icons::ColorRole::AccentText));
    new_task_button_->setIconSize(QSize(15, 15));
    connect(new_task_button_, &QPushButton::clicked, this, &DownloadPage::on_new_task_clicked);
    hero_layout->addWidget(new_task_button_);

    auto* root_layout = qobject_cast<QVBoxLayout*>(layout());
    if (root_layout) {
        root_layout->addWidget(hero_container);
    }
}

void DownloadPage::create_summary_cards()
{
    summary_container_ = new QWidget(this);
    summary_container_->setObjectName("downloadSummary");
    auto* summary_layout = new QHBoxLayout();
    summary_layout->setSpacing(12);

    auto create_card = [this, summary_layout](const QString& caption,
                                               QLabel** value_label,
                                               QLabel** caption_label) {
        auto* card = new QWidget(summary_container_);
        card->setObjectName("summaryCard");
        card->setMinimumWidth(kSummaryCardWidth);
        // 紧凑数值卡：固定高度，禁止被布局纵向拉伸（用户 bug 反馈）
        card->setFixedHeight(kSummaryCardHeight);
        elevation::apply(card, elevation::Level::Card);

        auto* card_layout = new QVBoxLayout(card);
        card_layout->setContentsMargins(16, 12, 16, 12);
        card_layout->setSpacing(2);

        auto* value = new QLabel("0", card);
        // display 档数值(UI-ELEVATION-001);summaryValue 留给旧字形标签
        value->setObjectName("statValue");
        card_layout->addWidget(value);

        auto* label = new QLabel(caption, card);
        label->setObjectName("summaryCaption");
        card_layout->addWidget(label);

        *value_label = value;
        *caption_label = label;
        summary_layout->addWidget(card);
    };

    // 两张卡按视图分派 caption+value（update_summary_cards）：
    // 下载中 = 活跃任务 + 当前速度；已完成 = 已完成 + 总大小。
    // 初始 caption 对应构造默认视图（Downloading）
    create_card(tr("活跃任务"), &summary_value_first_, &summary_caption_first_);
    create_card(tr("当前速度"), &summary_value_second_, &summary_caption_second_);
    summary_layout->addStretch();

    auto* root_layout = qobject_cast<QVBoxLayout*>(layout());
    if (root_layout) {
        summary_container_->setLayout(summary_layout);
        root_layout->addWidget(summary_container_);
    }
}

void DownloadPage::create_empty_state()
{
    empty_state_widget_ = new QWidget(this);
    empty_state_widget_->setObjectName("summaryCard");
    // 空态卡填满任务内容区，避免 232px 的最小高度在 720px 窗口中显得过小；
    // 较矮窗口仍保留足够高度，内部内容通过对称 stretch 保持垂直居中。
    empty_state_widget_->setMinimumHeight(kEmptyStateMinHeight);
    empty_state_widget_->setSizePolicy(QSizePolicy::Expanding,
                                       QSizePolicy::Expanding);
    elevation::apply(empty_state_widget_, elevation::Level::Popover);

    auto* layout = new QVBoxLayout(empty_state_widget_);
    layout->setContentsMargins(24, 36, 24, 36);
    layout->setSpacing(12);
    layout->addStretch(1);
    // 不在 layout 层设 AlignCenter：会给标签按 sizeHint 紧凑宽度分配，
    // 开了 wordWrap 的正文立即缩成窄列三行折行。标签各自内部居中 +
    // layout 默认横向撑满，正文按卡片全宽折行（正常单行）

    // 空态升级(UI-ELEVATION-001)：accent-soft 圆角图标盘，不再裸文字。
    // themed 图标每次取色走当前 token（盘底色走 QSS {{accent_soft}}）
    empty_state_icon_ = new QLabel(empty_state_widget_);
    empty_state_icon_->setObjectName("emptyStateGlyph");
    empty_state_icon_->setFixedSize(54, 54);
    empty_state_icon_->setAlignment(Qt::AlignCenter);
    empty_state_icon_->setPixmap(
        icons::themed(icons::Id::Download, icons::ColorRole::Accent).pixmap(26, 26));
    layout->addWidget(empty_state_icon_, 0, Qt::AlignHCenter);

    empty_state_title_ = new QLabel(tr("还没有任务"), empty_state_widget_);
    empty_state_title_->setObjectName("emptyStateTitle");
    empty_state_title_->setAlignment(Qt::AlignCenter);
    layout->addWidget(empty_state_title_);

    empty_state_body_ = new QLabel(tr("点击“新建下载”，或在顶部直接粘贴链接开始。"), empty_state_widget_);
    empty_state_body_->setObjectName("emptyStateBody");
    empty_state_body_->setAlignment(Qt::AlignCenter);
    empty_state_body_->setWordWrap(true);
    layout->addWidget(empty_state_body_);

    // 引导主按钮（accent 实底，与页头新建下载同槽）
    empty_state_button_ = new QPushButton(tr("新建下载"), empty_state_widget_);
    empty_state_button_->setObjectName("primaryButton");
    empty_state_button_->setCursor(Qt::PointingHandCursor);
    empty_state_button_->setMinimumWidth(160);
    connect(empty_state_button_, &QPushButton::clicked,
            this, &DownloadPage::on_new_task_clicked);
    layout->addWidget(empty_state_button_, 0, Qt::AlignHCenter);
    layout->addStretch(1);
}

void DownloadPage::create_header_bar()
{
    header_layout_ = new QHBoxLayout();
    header_layout_->setSpacing(8);
    header_layout_->setContentsMargins(0, 0, 0, 0);
    header_layout_->setObjectName("downloadToolbar");

    page_title_label_ = new QLabel(tr("下载中"), this);
    page_title_label_->setObjectName("pageTitle");
    header_layout_->addWidget(page_title_label_);
    header_layout_->addStretch();

    auto* segmented = new QWidget(this);
    segmented->setObjectName("viewSegmented");
    auto* seg_layout = new QHBoxLayout(segmented);
    seg_layout->setContentsMargins(3, 3, 3, 3);
    seg_layout->setSpacing(0);
    auto* group = new QButtonGroup(segmented);

    grid_view_button_ = new QPushButton(tr("卡片视图"), segmented);
    table_view_button_ = new QPushButton(tr("列表视图"), segmented);
    for (auto* button : {grid_view_button_, table_view_button_}) {
        button->setObjectName("viewSegmentButton");
        button->setCheckable(true);
        group->addButton(button);
        seg_layout->addWidget(button);
    }
    grid_view_button_->setChecked(display_style_ == TaskDisplayStyle::Grid);
    table_view_button_->setChecked(display_style_ == TaskDisplayStyle::Table);
    connect(grid_view_button_, &QPushButton::clicked, this,
            [this]() { set_display_style(TaskDisplayStyle::Grid); });
    connect(table_view_button_, &QPushButton::clicked, this,
            [this]() { set_display_style(TaskDisplayStyle::Table); });
    header_layout_->addWidget(segmented);

    more_button_ = new QPushButton(tr("批量操作"), this);
    more_button_->setObjectName("downloadBatchButton");
    connect(more_button_, &QPushButton::clicked, this, &DownloadPage::on_more_options_clicked);
    header_layout_->addWidget(more_button_);
}

void DownloadPage::create_task_table()
{
    task_table_ = new TaskTableWidget(this);
    task_table_->setColumnCount(9);
    task_table_->setHorizontalHeaderLabels({
        tr("标题"),       // 原型 ui-next 列名（原「文件名」）
        tr("进度"),
        tr("大小"),
        tr("速度/剩余"),  // 下载中=速度·剩余时间，已完成时表头切为「完成时间」
        tr("状态"),
        tr("做种"),
        tr("操作"),
        tr("来源"),       // 追加列，下载中=来源域名，已完成时表头切为「保存位置」
        tr("节点")        // 追加列，协议层节点计数（种子/连接；单源协议空值）
    });

    task_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    task_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    task_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    task_table_->setShowGrid(false);
    task_table_->setAlternatingRowColors(false);
    task_table_->setWordWrap(false);
    task_table_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    task_table_->verticalHeader()->setVisible(false);
    task_table_->horizontalHeader()->setStretchLastSection(false);
    task_table_->horizontalHeader()->setHighlightSections(false);
    // 表头与内容统一左对齐(扫描友好,表头不与内容错位)
    task_table_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    // 启用右键菜单
    task_table_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(task_table_, &QTableWidget::customContextMenuRequested,
            this, &DownloadPage::show_context_menu);

    // B18: 已完成任务双击 = 打开文件（迅雷语义；下载中视图双击无动作不变）
    connect(task_table_, &QTableWidget::cellDoubleClicked, this,
            [this](int row, int) {
                if (view_mode_ != DownloadViewMode::Completed) {
                    return;
                }
                if (const auto* record = record_at_row(row)) {
                    handle_completed_double_click(*record);
                }
            });

    // 拖拽排序：落定换位 + 会话期间挂起快照刷新
    connect(task_table_, &TaskTableWidget::reorderRequested,
            this, &DownloadPage::on_table_reorder);
    connect(task_table_, &TaskTableWidget::dragSessionChanged,
            this, &DownloadPage::on_drag_session);

    // 调整视觉顺序，保留拖拽和任务更新使用的逻辑列索引。
    auto* header = task_table_->horizontalHeader();
    const int column_order[] = {kColFilename, kColSize, kColSpeed, kColProgress,
                                kColStatus, kColSeed, kColExtra, kColNodes, kColAction};
    for (int visual = 0; visual < task_table_->columnCount(); ++visual) {
        header->moveSection(header->visualIndex(column_order[visual]), visual);
    }
    header->setMinimumSectionSize(48);
    header->setSectionResizeMode(kColFilename, QHeaderView::Fixed);
    task_table_->viewport()->installEventFilter(this);
    task_table_->setColumnWidth(kColProgress, 128);
    task_table_->setColumnWidth(kColSize, 88);
    task_table_->setColumnWidth(kColStatus, 76);
    task_table_->setColumnWidth(kColSeed, 150);
    task_table_->setColumnWidth(kColAction, 76);
    task_table_->setColumnWidth(kColExtra, 128);
    task_table_->setColumnWidth(kColNodes, 92);

    task_table_->setObjectName("taskTable");

    // 初始列显隐(构造默认视图 Downloading → 隐藏做种列)
    update_column_visibility();
}

void DownloadPage::set_view_mode(DownloadViewMode mode)
{
    const bool changed = (view_mode_ != mode);
    if (mode != DownloadViewMode::Downloading) {
        if (view_mode_ == DownloadViewMode::Downloading) {
            downloading_display_style_ = display_style_;
        }
        display_style_ = TaskDisplayStyle::Table;
    } else if (view_mode_ != DownloadViewMode::Downloading) {
        display_style_ = downloading_display_style_;
    }
    view_mode_ = mode;
    grid_view_button_->setChecked(display_style_ == TaskDisplayStyle::Grid);
    table_view_button_->setChecked(display_style_ == TaskDisplayStyle::Table);
    update_header_for_mode();
    // 列显隐随视图切换（重插行之前生效，避免错误列闪现）
    update_column_visibility();

    // 清空并按新过滤条件重新加载任务
    task_table_->setRowCount(0);
    row_by_task_id_.clear();
    rerender();

    // 视图模式实际变化时同步侧栏高亮。
    if (changed) {
        emit view_mode_changed(mode);
    }
}

void DownloadPage::update_header_for_mode()
{
    const bool completed = view_mode_ == DownloadViewMode::Completed;
    const bool sharing = view_mode_ == DownloadViewMode::Sharing;
    const bool downloads = view_mode_ == DownloadViewMode::Downloading;
    if (auto* hero = findChild<QWidget*>(QStringLiteral("downloadHero"))) {
        hero->hide();
    }
    // The downloading view already exposes live speed and task counts in the
    // application status bar. Keep the summary cards for completed totals only.
    summary_container_->setVisible(completed);
    grid_view_button_->parentWidget()->setVisible(downloads);
    new_task_button_->setText(completed ? tr("批量操作") : tr("新建下载"));
    new_task_button_->setObjectName(downloads ? "primaryButton" : "downloadBatchButton");
    new_task_button_->setIcon(!downloads
        ? QIcon{}
        : icons::themed(icons::Id::Plus, icons::ColorRole::AccentText));
    new_task_button_->style()->unpolish(new_task_button_);
    new_task_button_->style()->polish(new_task_button_);
    // New download is available from the application toolbar. Avoid a second
    // prominent action in the downloading page header.
    new_task_button_->setVisible(completed);
    more_button_->setVisible(downloads);
    if (page_title_label_) {
        page_title_label_->setText(completed ? tr("已完成") : sharing ? tr("分享中") : tr("下载中"));
    }

    switch (view_mode_) {
        case DownloadViewMode::Downloading:
            hero_title_label_->setText(tr("下载中"));
            hero_description_label_->setText(tr("优先关注活跃任务、速度与剩余进度。"));
            break;
        case DownloadViewMode::Completed:
            hero_title_label_->setText(tr("已完成"));
            hero_description_label_->setText(tr("已下载完成的任务，可继续做种或移到回收站。"));
            break;
        case DownloadViewMode::Sharing:
            hero_title_label_->setText(tr("分享中"));
            hero_description_label_->setText(tr("正在向其他 peer 提供数据的任务及实时上传速度。"));
            break;
    }
}

QString DownloadPage::filename_for(const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    if (!snapshot.output_path.empty()) {
        const QFileInfo info(QString::fromStdString(snapshot.output_path));
        const QString name = info.fileName();
        if (!name.isEmpty()) {
            return name;
        }
    }
    // 回退：从 URL 取最后一段（去掉查询串）
    const QString url = QString::fromStdString(snapshot.url);
    const int slash = url.lastIndexOf('/');
    QString name = (slash >= 0 && slash < url.length() - 1) ? url.mid(slash + 1) : url;
    const int query = name.indexOf('?');
    if (query >= 0) {
        name = name.left(query);
    }
    return name;
}

void DownloadPage::update_tasks(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks)
{
    // 拖拽会话期间挂起刷新：行被重建会使落点行号失真，
    // 会话结束（on_drag_session false）时补刷最后一份快照
    if (drag_active_) {
        pending_tasks_ = tasks;
        has_pending_tasks_ = true;
        return;
    }

    // UI-DL-007：刷新前按 id 记录选中——行重建/移位后选择模型索引失效，
    // 验收要求「列表刷新后按任务 ID 保持选择」；已消失的任务自然落选
    const auto keep_selected_ids = selected_task_ids();

    // 重建记录表：不再存在的任务随之消失
    QHash<qulonglong, TaskRecord> fresh;
    fresh.reserve(static_cast<int>(tasks.size()) * 2);
    for (const auto& snap : tasks) {
        TaskRecord record;
        record.snapshot = snap;
        record.filename = filename_for(snap);
        if (record.filename.isEmpty()) {
            record.filename = tr("(unknown)");
        }
        record.save_path = QString::fromStdString(snap.output_path);
        record.size_text = snap.total_bytes > 0 ? format_bytes(snap.total_bytes) : "-";
        record.status_text = semantic::status_display_text(snap.status);
        record.error_text = QString::fromStdString(snap.error_message);
        fresh.insert(static_cast<qulonglong>(snap.id), record);
    }
    task_records_ = std::move(fresh);

    // 删除已消失任务的行
    QSet<qulonglong> live_keys;
    for (auto it = task_records_.cbegin(); it != task_records_.cend(); ++it) {
        live_keys.insert(it.key());
    }
    for (auto it = row_by_task_id_.begin(); it != row_by_task_id_.end();) {
        if (!live_keys.contains(it.key())) {
            const int row = it.value();
            task_table_->removeRow(row);
            it = row_by_task_id_.erase(it);
            for (auto row_it = row_by_task_id_.begin(); row_it != row_by_task_id_.end(); ++row_it) {
                if (row_it.value() > row) {
                    row_it.value() -= 1;
                }
            }
        } else {
            ++it;
        }
    }

    rerender();

    // 选中按 id 还原（行序变化不破坏选择；消失任务跳过）
    if (!keep_selected_ids.isEmpty() && task_table_->selectionModel()) {
        task_table_->selectionModel()->clearSelection();
        // 差异 42：程序化重选不设 current，右键菜单「命中选中行进批量
        // 菜单」判定与用户点选不一致；先把 current 设到首个仍在的还原行，
        // 再逐行补选（setCurrentCell 会清空选择，顺序不可颠倒）
        for (const auto id : keep_selected_ids) {
            const auto it = row_by_task_id_.constFind(static_cast<qulonglong>(id));
            if (it != row_by_task_id_.constEnd()) {
                task_table_->setCurrentCell(it.value(), 0);
                break;
            }
        }
        for (const auto id : keep_selected_ids) {
            const auto it = row_by_task_id_.constFind(static_cast<qulonglong>(id));
            if (it == row_by_task_id_.constEnd()) {
                continue;
            }
            const auto index = task_table_->model()->index(it.value(), 0);
            task_table_->selectionModel()->select(
                index, QItemSelectionModel::Select | QItemSelectionModel::Rows);
        }
    }
}

void DownloadPage::rerender()
{
    // 合成传输行先擦再挂：任务行的插入点计算只看任务行号表，传输行
    // 在场会让中间插入落到传输行之后
    remove_device_transfer_rows();
    rebuild_display_positions();

    for (auto it = task_records_.begin(); it != task_records_.end(); ++it) {
        TaskRecord& record = it.value();
        const auto& snap = record.snapshot;
        record.size_text = snap.total_bytes > 0 ? format_bytes(snap.total_bytes) : "-";
        record.status_text = semantic::status_display_text(snap.status);
        record.error_text = QString::fromStdString(snap.error_message);
        sync_task_row(record);
    }

    // 刷新可见行的动态列（大小/速度/状态/进度）
    for (auto it = row_by_task_id_.cbegin(); it != row_by_task_id_.cend(); ++it) {
        const auto* record = record_by_id(it.key());
        if (record) {
            update_row_texts(it.value(), *record);
        }
    }

    update_summary_cards();
    update_column_visibility();

    // 设备间传输行挂在任务表尾部（todo UI-D2D-001；任务行就位后再插，
    // 行号表互不干扰）
    append_device_transfer_rows();

    // 如果是网格视图，刷新网格显示
    if (display_style_ == TaskDisplayStyle::Grid) {
        sync_task_grid();
    }
    update_empty_state();
}

void DownloadPage::update_device_transfers(
    const std::vector<DeviceTransferSnapshot>& transfers)
{
    device_transfers_ = transfers;
    // 重挂走 rerender：先擦旧传输行再按当前视图/过滤追加（任务行不动）
    rerender();
}

void DownloadPage::set_device_transfer_enabled(bool enabled)
{
    device_transfer_enabled_ = enabled;
}

QString DownloadPage::transfer_status_text(const DeviceTransferSnapshot& row) const
{
    const bool send = row.direction == QStringLiteral("send");
    if (row.status == QStringLiteral("queued")) {
        return send ? tr("排队发送") : tr("排队接收");
    }
    if (row.status == QStringLiteral("sending")) {
        return send ? tr("发送中") : tr("接收中");
    }
    if (row.status == QStringLiteral("done")) {
        return send ? tr("已发送") : tr("已接收");
    }
    if (row.status == QStringLiteral("failed")) {
        return send ? tr("发送失败") : tr("接收失败");
    }
    if (row.status == QStringLiteral("refused")) {
        return tr("对方拒绝");
    }
    if (row.status == QStringLiteral("canceled")) {
        return tr("已取消");
    }
    return row.status;
}

void DownloadPage::remove_device_transfer_rows()
{
    if (transfer_id_by_row_.isEmpty()) {
        return;
    }
    // 从大到小删行，行号不漂移；任务行号表不受影响（传输行恒在尾部）
    QList<int> rows = transfer_id_by_row_.keys();
    std::sort(rows.begin(), rows.end(), std::greater<int>());
    for (const int row : rows) {
        task_table_->removeRow(row);
    }
    transfer_id_by_row_.clear();
}

void DownloadPage::append_device_transfer_rows()
{
    if (device_transfers_.empty()) {
        return;
    }
    for (const auto& row : device_transfers_) {
        const bool active = row.status == QStringLiteral("queued")
                            || row.status == QStringLiteral("sending");
        // 活动行归「下载中」视图、终态行归「已完成」视图（todo 语义：
        // 进度在下载列表以「设备间传输」类别展示）
        const bool visible = view_mode_ == DownloadViewMode::Downloading
            ? active
            : view_mode_ == DownloadViewMode::Completed && !active;
        if (!visible) {
            continue;
        }
        const int r = task_table_->rowCount();
        task_table_->insertRow(r);
        task_table_->setRowHeight(r, kRowHeight);

        // 标题（不带任务 UserRole——右键菜单据此走传输分支）
        const QString device_tag = row.device_id.left(8);
        auto* name_item = new QTableWidgetItem(row.name);
        name_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        name_item->setToolTip(tr("设备间传输 · 对端 %1").arg(device_tag));
        task_table_->setItem(r, 0, name_item);

        // 进度（活动行 = 已确认字节口径；终态满格）
        const int pct = row.size > 0
                            ? static_cast<int>(qMin<quint64>(
                                  100, row.transferred * 100 / row.size))
                            : (row.status == QStringLiteral("done") ? 100 : 0);
        auto* progress_widget = new QWidget(this);
        auto* progress_layout = new QHBoxLayout(progress_widget);
        progress_layout->setContentsMargins(12, 0, 10, 0);
        progress_layout->setSpacing(0);
        auto* progress_bar = new QProgressBar(progress_widget);
        progress_bar->setRange(0, 100);
        progress_bar->setValue(pct);
        progress_bar->setTextVisible(false);
        progress_bar->setObjectName("taskProgressBar");
        progress_bar->setFixedHeight(5);
        // 与任务行同列同形态:仅进度条,百分比进 tooltip
        progress_bar->setToolTip(QString::number(pct) + QLatin1Char('%'));
        progress_layout->addWidget(progress_bar, 1);
        task_table_->setCellWidget(r, 1, progress_widget);

        auto* size_item = new QTableWidgetItem(
            row.size > 0 ? format_bytes(row.size) : QStringLiteral("-"));
        size_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        task_table_->setItem(r, 2, size_item);

        auto* speed_item = new QTableWidgetItem(QStringLiteral("—"));
        speed_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        task_table_->setItem(r, 3, speed_item);

        auto* status_item = new QTableWidgetItem(transfer_status_text(row));
        status_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        if (!row.reason.isEmpty()) {
            status_item->setToolTip(row.reason);
        }
        task_table_->setItem(r, 4, status_item);

        task_table_->setItem(r, 5, new QTableWidgetItem(QString()));  // 做种
        auto* extra_item = new QTableWidgetItem(tr("设备间传输"));
        extra_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        extra_item->setToolTip(tr("对端设备 %1").arg(row.device_id));
        task_table_->setItem(r, kColExtra, extra_item);
        task_table_->setItem(r, kColNodes, new QTableWidgetItem(QString()));

        // 操作列：留空（取消走右键菜单）
        task_table_->setCellWidget(r, 6, new QWidget(this));

        transfer_id_by_row_.insert(r, row.id);
    }
}

bool DownloadPage::should_show(const falcon::daemon::rpc::TaskSnapshot& snapshot) const
{
    // 顶栏搜索框过滤(单点入口:表格与网格视图共用本谓词)
    if (!text_filter_.isEmpty()
            && !filename_for(snapshot).contains(text_filter_, Qt::CaseInsensitive)) {
        return false;
    }

    switch (view_mode_) {
        case DownloadViewMode::Downloading:
            // Failed 归入下载中视图（语义见 services/task_visibility.hpp）：
            // 失败任务可「继续」重试，两个视图都不可见 = 凭空消失
            return task_visibility::visible_in_downloading(snapshot.status);
        case DownloadViewMode::Completed:
            return task_visibility::visible_in_completed(snapshot.status);
        case DownloadViewMode::Sharing:
            return snapshot.seeding_active || snapshot.upload_active;
    }
    return false;
}

void DownloadPage::sync_task_row(const TaskRecord& record)
{
    const qulonglong key = static_cast<qulonglong>(record.snapshot.id);

    if (!should_show(record.snapshot)) {
        remove_task_row(key);
        return;
    }

    if (row_by_task_id_.contains(key)) {
        return;  // 行已存在，动态列由 rerender 统一更新
    }

    // 按显示顺序定位插入点——task_records_ 是 QHash 无序遍历,
    // 直接 append 会让行序随机(每次全量重建都可能变化)。
    // 排序键 = (order 位置, id)：未入 order 的任务排最后,之间按 id 升序
    const int kUnknownPos = std::numeric_limits<int>::max();
    const int key_pos = display_pos_.value(key, kUnknownPos);
    int row = task_table_->rowCount();
    for (auto it = row_by_task_id_.cbegin(); it != row_by_task_id_.cend(); ++it) {
        const int other_pos = display_pos_.value(it.key(), kUnknownPos);
        const bool other_above = (other_pos != key_pos)
                                     ? (other_pos < key_pos)
                                     : (it.key() < key);
        if (other_above) {
            continue;
        }
        row = std::min(row, it.value());
    }
    task_table_->insertRow(row);
    // 中间插入把后续行往下推,既有行号同步 +1(与 remove_task_row 的 -1 对称)
    for (auto it = row_by_task_id_.begin(); it != row_by_task_id_.end(); ++it) {
        if (it.value() >= row) {
            it.value() += 1;
        }
    }
    task_table_->setRowHeight(row, kRowHeight);
    row_by_task_id_.insert(key, row);

    // 文件名
    auto* name_item = new QTableWidgetItem(record.filename);
    name_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    auto name_font = name_item->font();
    name_font.setWeight(QFont::DemiBold);
    name_item->setFont(name_font);
    name_item->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(key));
    task_table_->setItem(row, 0, name_item);

    // 进度列 = 仅进度条(原型 mini-progress 无百分比文字;数值改挂 tooltip)
    auto* progress_widget = new QWidget(this);
    auto* progress_layout = new QHBoxLayout(progress_widget);
    progress_layout->setContentsMargins(12, 0, 10, 0);
    progress_layout->setSpacing(0);

    auto* progress_bar = new QProgressBar(progress_widget);
    progress_bar->setRange(0, 100);
    progress_bar->setValue(0);
    progress_bar->setTextVisible(false);
    progress_bar->setObjectName("taskProgressBar");
    progress_bar->setFixedHeight(5);
    progress_bar->setToolTip(QStringLiteral("0%"));
    progress_layout->addWidget(progress_bar, 1);

    task_table_->setCellWidget(row, 1, progress_widget);

    // 大小
    auto* size_item = new QTableWidgetItem(record.size_text);
    size_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    task_table_->setItem(row, 2, size_item);

    // 速度（下载中=速度·剩余时间，已完成=完成时刻；表头随视图切换）
    auto* speed_item = new QTableWidgetItem(speed_display_text(record.snapshot));
    speed_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    speed_item->setToolTip(speed_display_tooltip(record.snapshot));
    task_table_->setItem(row, 3, speed_item);

    // 状态
    auto* status_item = new QTableWidgetItem(record.status_text);
    status_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    // Semantic status color (UI-ELEVATION-001); the raw status rides
    // under kStatusDataRole so TaskTableWidget re-applies colors on
    // theme switches (table items bypass QSS).
    status_item->setData(semantic::kStatusDataRole,
                         static_cast<int>(record.snapshot.status));
    status_item->setData(Qt::ForegroundRole,
                         QBrush(semantic::status_color(record.snapshot.status)));
    task_table_->setItem(row, 4, status_item);

    // 做种(状态 · ratio · 时长;上传/下载量收进 tooltip)
    auto* seed_item = new QTableWidgetItem(seed_column_text(record.snapshot));
    seed_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    task_table_->setItem(row, 5, seed_item);

    // 追加列：下载中=来源域名，已完成=保存位置（表头随视图切换）
    auto* extra_item = new QTableWidgetItem(extra_column_text(record.snapshot));
    extra_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    extra_item->setToolTip(extra_item->text());
    task_table_->setItem(row, kColExtra, extra_item);

    // 追加列：协议层节点计数（种子 · 连接；单源协议恒空值）
    auto* nodes_item = new QTableWidgetItem(node_column_text(record.snapshot));
    nodes_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    task_table_->setItem(row, kColNodes, nodes_item);

    // 操作按钮(图标化;暂停⇄继续按状态切换,click 统一走状态分发)
    auto* actions_widget = new QWidget(this);
    auto* actions_layout = new QHBoxLayout(actions_widget);
    actions_layout->setContentsMargins(4, 0, 4, 0);
    actions_layout->setSpacing(4);

    // 暂停⇄继续按状态切换;终态(已完成/已取消)与排队中无暂停语义,按钮隐藏
    const auto row_status = record.snapshot.status;
    const bool pausable = row_status == falcon::TaskStatus::Downloading ||
                          row_status == falcon::TaskStatus::Preparing;
    const bool resumable = row_status == falcon::TaskStatus::Paused ||
                           row_status == falcon::TaskStatus::Failed;
    auto* pause_btn = new QToolButton(actions_widget);
    pause_btn->setObjectName("rowActionButton");
    pause_btn->setIcon(icons::themed(resumable ? icons::Id::Play : icons::Id::Pause,
                                     icons::ColorRole::TextSecondary));
    pause_btn->setAutoRaise(true);
    pause_btn->setToolTip(resumable ? tr("继续") : tr("暂停"));
    pause_btn->setProperty("taskId", QVariant::fromValue<qulonglong>(key));
    pause_btn->setVisible(pausable || resumable);
    connect(pause_btn, &QToolButton::clicked, this, &DownloadPage::on_pause_selected);
    actions_layout->addWidget(pause_btn);

    auto* quick_action_btn = new QToolButton(actions_widget);
    quick_action_btn->setObjectName(row_status == falcon::TaskStatus::Completed
                                        ? "openCompletedButton"
                                        : "rowActionButton");
    quick_action_btn->setAutoRaise(true);
    quick_action_btn->setProperty("taskId", QVariant::fromValue<qulonglong>(key));
    if (row_status == falcon::TaskStatus::Completed) {
        quick_action_btn->setIcon(
            icons::themed(icons::Id::FolderOpen, icons::ColorRole::TextSecondary));
        quick_action_btn->setToolTip(tr("打开所在文件夹"));
        connect(quick_action_btn, &QToolButton::clicked, this, [this, key]() {
            const auto* current = record_by_id(key);
            if (current) {
                open_completed_target(current->save_path, true);
            }
        });
    } else {
        quick_action_btn->setIcon(
            icons::themed(icons::Id::Trash, icons::ColorRole::TextSecondary));
        quick_action_btn->setToolTip(tr("删除"));
        connect(quick_action_btn, &QToolButton::clicked, this,
                &DownloadPage::on_delete_selected);
    }
    actions_layout->addWidget(quick_action_btn);

    task_table_->setCellWidget(row, 6, actions_widget);
}

void DownloadPage::update_row_texts(int row, const TaskRecord& record)
{
    const auto& snap = record.snapshot;
    const int pct = static_cast<int>(snap.progress * 100.0);

    if (auto* name_item = task_table_->item(row, 0)) {
        name_item->setText(record.filename);
        name_item->setToolTip(record.filename);
    }
    if (auto* size_item = task_table_->item(row, 2)) {
        size_item->setText(record.size_text);
    }
    if (auto* speed_item = task_table_->item(row, kColSpeed)) {
        if (view_mode_ == DownloadViewMode::Sharing) {
            speed_item->setText(format_speed(snap.upload_speed));
            speed_item->setToolTip(tr("当前上传速度：%1").arg(format_speed(snap.upload_speed)));
            speed_item->setData(Qt::UserRole,
                                QVariant::fromValue<qulonglong>(snap.upload_speed));
        } else {
            speed_item->setData(Qt::UserRole, QVariant{});
            const bool active = snap.status == falcon::TaskStatus::Downloading ||
                                snap.status == falcon::TaskStatus::Preparing;
            speed_item->setText(active ? format_speed(snap.speed) : speed_display_text(snap));
            speed_item->setToolTip(active ? speed_display_text(snap) : speed_display_tooltip(snap));
        }
    }
    if (auto* status_item = task_table_->item(row, 4)) {
        status_item->setText(view_mode_ == DownloadViewMode::Sharing
            ? (snap.seeding_active ? tr("做种中") : tr("P2P 上传中"))
            : record.status_text);
        // Status may have transitioned between polls; keep the semantic
        // role data and foreground color in lockstep with the text.
        status_item->setData(semantic::kStatusDataRole,
                             static_cast<int>(snap.status));
        status_item->setData(Qt::ForegroundRole,
                             QBrush(semantic::status_color(snap.status)));
    }
    if (auto* seed_item = task_table_->item(row, 5)) {
        seed_item->setText(seed_column_text(snap));
        seed_item->setToolTip(seed_column_tooltip(snap));
    }
    if (auto* extra_item = task_table_->item(row, kColExtra)) {
        const QString extra = extra_column_text(snap);
        extra_item->setText(extra);
        extra_item->setToolTip(extra);
    }
    if (auto* nodes_item = task_table_->item(row, kColNodes)) {
        nodes_item->setText(node_column_text(snap));
    }
    if (auto* widget = task_table_->cellWidget(row, 1)) {
        if (auto* bar = widget->findChild<QProgressBar*>()) {
            bar->setValue(std::max(0, std::min(100, pct)));
            const bool failed = snap.status == falcon::TaskStatus::Failed;
            if (bar->property("failed").toBool() != failed) {
                bar->setProperty("failed", failed);
                bar->style()->unpolish(bar);
                bar->style()->polish(bar);
            }
            // 进度条 tooltip 承载百分比(列内不再铺数字文字,对齐原型)
            bar->setToolTip(QString::number(pct) + QLatin1Char('%'));
        }
    }
}

void DownloadPage::remove_task_row(qulonglong key)
{
    if (!row_by_task_id_.contains(key)) {
        return;
    }
    const int row = row_by_task_id_.value(key);
    task_table_->removeRow(row);
    row_by_task_id_.remove(key);
    for (auto it = row_by_task_id_.begin(); it != row_by_task_id_.end(); ++it) {
        if (it.value() > row) {
            it.value() -= 1;
        }
    }
}

void DownloadPage::set_task_order(const std::vector<falcon::TaskId>& order)
{
    task_order_ = order;
    // 启动时装载可能早于首份快照(此时无行可排),rerender 时自然生效
    if (task_table_ && task_table_->rowCount() > 0) {
        rebuild_table_rows();
    }
}

void DownloadPage::rebuild_display_positions()
{
    display_pos_.clear();
    std::vector<falcon::TaskId> id_list;
    id_list.reserve(static_cast<std::size_t>(task_records_.size()));
    for (auto it = task_records_.cbegin(); it != task_records_.cend(); ++it) {
        id_list.push_back(static_cast<falcon::TaskId>(it.key()));
    }
    const std::vector<falcon::TaskId> sorted =
        task_order::sort_ids(task_order_, id_list);
    display_pos_.reserve(static_cast<int>(sorted.size()) * 2);
    for (std::size_t i = 0; i < sorted.size(); ++i) {
        display_pos_.insert(static_cast<qulonglong>(sorted[static_cast<int>(i)]),
                            static_cast<int>(i));
    }
}

void DownloadPage::rebuild_table_rows()
{
    // 全量重插(与 set_view_mode 同款模式)——就地移动行的方案对
    // cellWidget(进度条/操作钮)搬迁过于侵入,收益不成比例
    task_table_->setRowCount(0);
    row_by_task_id_.clear();
    rerender();
}

void DownloadPage::on_table_reorder(int from_row, int to_row)
{
    // 当前可见行(含过滤/视图模式)的 id 序列——表格外(被过滤或另一
    // 视图)的任务保持各自位置不动,只有可见子集按新序重排
    std::vector<falcon::TaskId> visible;
    const int rows = task_table_->rowCount();
    visible.reserve(static_cast<std::size_t>(rows));
    for (int r = 0; r < rows; ++r) {
        if (const auto* item = task_table_->item(r, 0)) {
            visible.push_back(static_cast<falcon::TaskId>(
                item->data(Qt::UserRole).toULongLong()));
        }
    }

    const std::vector<falcon::TaskId> moved = task_order::move_to(
        visible, static_cast<std::size_t>(from_row), static_cast<std::size_t>(to_row));
    task_order_ = task_order::apply_drag(task_order_, moved);

    // 剪掉已消失任务的 id:防 QSettings 无限增长 + 限制陈旧 id 影响面
    std::vector<falcon::TaskId> pruned;
    pruned.reserve(task_order_.size());
    for (const falcon::TaskId id : task_order_) {
        if (task_records_.contains(static_cast<qulonglong>(id))) {
            pruned.push_back(id);
        }
    }
    task_order_ = std::move(pruned);

    rebuild_table_rows();
    emit task_order_changed(
        QString::fromStdString(task_order::serialize(task_order_)));
}

void DownloadPage::on_drag_session(bool active)
{
    if (drag_active_ == active) {
        return;
    }
    drag_active_ = active;
    // 会话结束:补刷挂起的最后一份快照(期间可能有多份,只留最新即可)
    if (!active && has_pending_tasks_) {
        has_pending_tasks_ = false;
        update_tasks(pending_tasks_);
    }
}

const DownloadPage::TaskRecord* DownloadPage::record_by_id(qulonglong key) const
{
    auto it = task_records_.constFind(key);
    return it == task_records_.constEnd() ? nullptr : &it.value();
}

const DownloadPage::TaskRecord* DownloadPage::selected_record() const
{
    if (!task_table_ || !task_table_->selectionModel()) {
        return nullptr;
    }

    const auto selected_rows = task_table_->selectionModel()->selectedRows();
    if (selected_rows.isEmpty()) {
        return nullptr;
    }

    auto* item = task_table_->item(selected_rows.first().row(), 0);
    if (!item) {
        return nullptr;
    }

    return record_by_id(item->data(Qt::UserRole).toULongLong());
}

const DownloadPage::TaskRecord* DownloadPage::record_from_sender() const
{
    const QObject* sender_object = sender();
    if (!sender_object) {
        return nullptr;
    }

    const QVariant task_id_var = sender_object->property("taskId");
    if (!task_id_var.isValid()) {
        return nullptr;
    }

    return record_by_id(task_id_var.toULongLong());
}

const DownloadPage::TaskRecord* DownloadPage::record_at_row(int row) const
{
    if (row < 0 || row >= task_table_->rowCount()) {
        return nullptr;
    }

    auto* item = task_table_->item(row, 0);
    if (!item) {
        return nullptr;
    }

    return record_by_id(item->data(Qt::UserRole).toULongLong());
}

QList<falcon::TaskId> DownloadPage::selected_task_ids() const
{
    QList<falcon::TaskId> ids;
    if (!task_table_ || !task_table_->selectionModel()) {
        return ids;
    }
    const auto selected_rows = task_table_->selectionModel()->selectedRows();
    ids.reserve(selected_rows.size());
    for (const auto& index : selected_rows) {
        auto* item = task_table_->item(index.row(), 0);
        if (item) {
            ids.append(static_cast<falcon::TaskId>(
                item->data(Qt::UserRole).toULongLong()));
        }
    }
    return ids;
}

void DownloadPage::remove_selected_to_trash()
{
    // 每个选中 id 单独发一次信号：与单选删除同链路（MainWindow 落
    // 回收站路径），批量动作只影响选中项
    const auto ids = selected_task_ids();
    for (const auto id : ids) {
        emit remove_task_requested(id);
    }
}

void DownloadPage::purge_selected_tasks()
{
    confirm_task_purge(selected_task_ids());
}

void DownloadPage::confirm_task_purge(const QList<falcon::TaskId>& ids)
{
    if (ids.isEmpty()) {
        return;
    }
    // 一次确认覆盖全部选中项（逐条弹窗会被 N 连击成灾难）
    const auto answer = QMessageBox::warning(
        this, tr("彻底删除"),
        tr("将对 %1 个选中任务彻底删除，不可恢复，确认继续？").arg(ids.size()),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        return;
    }
    for (const auto id : ids) {
        emit purge_task_requested(id);
    }
}

void DownloadPage::purge_selected_tasks_immediate()
{
    // 无确认版：无头测试环境模态对话框会阻塞，菜单路径挂确认包装
    const auto ids = selected_task_ids();
    for (const auto id : ids) {
        emit purge_task_requested(id);
    }
}

void DownloadPage::select_all_completed_tasks()
{
    // 网格卡片无选中模型（多选仅表格视图，见 update_column_visibility）
    if (task_table_ && display_style_ == TaskDisplayStyle::Table) {
        task_table_->selectAll();
    }
}

bool DownloadPage::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Resize) {
        if (grid_scroll_area_ && watched == grid_scroll_area_->viewport()) {
            reflow_task_grid();
        } else if (task_table_ && watched == task_table_->viewport()) {
            fit_task_table();
        }
    }

    // UI-DL-012: 卡片聚焦跟踪——快捷键的「当前卡片」= 最后聚焦的卡
    // （ClickFocus 聚焦，QSS #taskCard:focus 出环）；不吞事件
    if (event->type() == QEvent::FocusIn) {
        if (auto* card = qobject_cast<QWidget*>(watched)) {
            const QVariant task_id_var = card->property("taskId");
            if (task_id_var.isValid()) {
                grid_current_id_ = static_cast<falcon::TaskId>(
                    task_id_var.toULongLong());
            }
        }
    }

    // B18: 网格卡片双击——卡片本体是普通 QWidget（taskId 属性在卡上，
    // 子控件忽略鼠标事件后冒泡回卡片），只在已完成视图响应
    if (event->type() == QEvent::MouseButtonDblClick &&
        view_mode_ == DownloadViewMode::Completed) {
        if (auto* card = qobject_cast<QWidget*>(watched)) {
            const QVariant task_id_var = card->property("taskId");
            if (task_id_var.isValid()) {
                if (const auto* record = record_by_id(task_id_var.toULongLong())) {
                    handle_completed_double_click(*record);
                    return true;
                }
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void DownloadPage::handle_completed_double_click(const TaskRecord& record)
{
    // 双击行为每次事件时即时读取设置（设置页改动即时落盘，无需额外接线）：
    // 0 = 打开文件（默认） / 1 = 打开所在文件夹
    QSettings settings;
    const int action =
        settings.value("desktop/completed_double_click_action", 0).toInt();
    open_completed_target(record.save_path, action == 1);
}

void DownloadPage::open_completed_target(const QString& save_path, bool open_folder)
{
    if (save_path.isEmpty()) {
        QMessageBox::warning(this, tr("无法打开"),
                             tr("无法确定该任务的文件位置。"));
        return;
    }

    const QFileInfo file_info(save_path);
    const QString target = open_folder ? file_info.absolutePath()
                                       : file_info.absoluteFilePath();
    const QString target_kind = open_folder ? tr("文件夹") : tr("文件");

    if (!QFileInfo::exists(target)) {
        // B18: 文件/文件夹不存在或已被移动时明确提示（不静默），顺带给
        // 「打开所在文件夹」出口
        QMessageBox box(QMessageBox::Warning, tr("%1不存在").arg(target_kind),
                        tr("%1不存在或已被移动：\n%2").arg(target_kind, target),
                        QMessageBox::Close, this);
        QPushButton* open_dir_btn =
            box.addButton(tr("打开所在文件夹"), QMessageBox::ActionRole);
        box.exec();
        if (box.clickedButton() == open_dir_btn) {
            const QString dir = file_info.absolutePath();
            if (QFileInfo::exists(dir)) {
                QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
            } else {
                QMessageBox::warning(
                    this, tr("文件夹不存在"),
                    tr("文件夹不存在或已被移动：\n%1").arg(dir));
            }
        }
        return;
    }

    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(target))) {
        QMessageBox::warning(this, tr("打开失败"),
                             tr("系统没有找到能打开「%1」的程序。").arg(target));
    }
}

// ============================================================
// 任务菜单快捷键（todo UI-DL-012）：菜单项与页面快捷键共用同一实现
// ============================================================

void DownloadPage::pause_or_resume_task(falcon::TaskId id,
                                        falcon::TaskStatus status)
{
    // 与表格/卡片菜单的状态分支同语义：下载中/准备中 → 暂停；
    // 暂停/失败 → 继续；其余状态（排队/终态）无动作
    if (status == falcon::TaskStatus::Downloading ||
        status == falcon::TaskStatus::Preparing) {
        emit pause_requested(id);
    } else if (status == falcon::TaskStatus::Paused ||
               status == falcon::TaskStatus::Failed) {
        emit resume_requested(id);
    }
}

void DownloadPage::copy_task_url(const QString& url)
{
    if (!url.isEmpty()) {
        QApplication::clipboard()->setText(url);
    }
}

void DownloadPage::open_task_folder(const QString& save_path)
{
    open_completed_target(save_path, true);
}

void DownloadPage::open_task_file(const QString& save_path)
{
    open_completed_target(save_path, false);
}

const DownloadPage::TaskRecord* DownloadPage::current_record_for_shortcut()
    const
{
    // 表格视图 = 选中行；卡片视图 = 最后聚焦的卡片（无聚焦/任务已移除
    // → nullptr，快捷键静默不动，与「无选中时菜单条目置灰」同口径）
    if (display_style_ == TaskDisplayStyle::Grid) {
        return record_by_id(grid_current_id_);
    }
    return selected_record();
}

void DownloadPage::install_task_shortcuts()
{
    // Keep task shortcuts available with the context menu closed. The same
    // task actions and confirmation dialogs are used by both views.
    // 作用域：表格锚在表自身（表格持有键盘焦点时生效——搜索框等页面
    // 其余控件的 Ctrl+C/Return 自身语义不受影响）；卡片锚在网格容器
    // （WidgetWithChildrenShortcut，卡片 ClickFocus 聚焦后生效）。
    auto add_shortcut = [this](QWidget* parent, Qt::ShortcutContext context,
                               const char* key,
                               const std::function<void()>& action) {
        auto* sc = new QShortcut(QKeySequence(QLatin1String(key)), parent);
        sc->setContext(context);
        connect(sc, &QShortcut::activated, this, action);
    };

    auto run_current_pause = [this]() {
        if (const TaskRecord* record = current_record_for_shortcut()) {
            pause_or_resume_task(record->snapshot.id, record->snapshot.status);
        }
    };
    auto run_current_copy = [this]() {
        if (const TaskRecord* record = current_record_for_shortcut()) {
            copy_task_url(QString::fromStdString(record->snapshot.url));
        }
    };
    auto run_current_open = [this](bool open_file) {
        const TaskRecord* record = current_record_for_shortcut();
        if (!record) {
            return;
        }
        // 「打开文件」菜单项仅已完成视图存在 → 快捷键同门槛；
        // 「打开所在文件夹」两视图常驻 → 无状态门槛
        if (open_file &&
            record->snapshot.status != falcon::TaskStatus::Completed) {
            return;
        }
        open_file ? open_task_file(record->save_path)
                  : open_task_folder(record->save_path);
    };

    const QList<QPair<const char*, std::function<void()>>> bindings = {
        {"Ctrl+P", run_current_pause},
        {"Ctrl+C", run_current_copy},
        {"Ctrl+E", [run_current_open]() { run_current_open(false); }},
        {"Return", [run_current_open]() { run_current_open(true); }},
        {"Ctrl+I", [this]() {
            if (const auto* record = current_record_for_shortcut()) {
                const auto snapshot = record->snapshot;
                emit file_details_requested(snapshot);
            }
        }},
        {"Ctrl+Y", [this]() {
            if (const auto* record = current_record_for_shortcut();
                record && record->snapshot.status == falcon::TaskStatus::Completed) {
                const auto path = record->save_path;
                emit add_to_cloud_requested(path);
            }
        }},
        {"Del", [this]() {
            if (display_style_ == TaskDisplayStyle::Table && !selected_task_ids().isEmpty()) {
                remove_selected_to_trash();
            } else if (const auto* record = current_record_for_shortcut()) {
                emit remove_task_requested(record->snapshot.id);
            }
        }},
        {"Shift+Del", [this]() {
            if (view_mode_ != DownloadViewMode::Completed) {
                return;
            }
            if (display_style_ == TaskDisplayStyle::Table && !selected_task_ids().isEmpty()) {
                purge_selected_tasks();
            } else if (const auto* record = current_record_for_shortcut()) {
                confirm_task_purge({record->snapshot.id});
            }
        }},
        {"F2", [this]() {
            if (const auto* record = current_record_for_shortcut();
                record && record->snapshot.status == falcon::TaskStatus::Completed &&
                (display_style_ != TaskDisplayStyle::Table || selected_task_ids().size() <= 1)) {
                request_task_rename(record->snapshot.id,
                    QFileInfo(QString::fromStdString(record->snapshot.output_path)).fileName());
            }
        }},
    };
    for (const auto& [key, action] : bindings) {
        add_shortcut(task_table_, Qt::WidgetShortcut, key, action);
        add_shortcut(grid_widget_, Qt::WidgetWithChildrenShortcut, key, action);
    }
}

void DownloadPage::update_summary_cards()
{
    // 两卡按视图分派（用户反馈：下载中视图出现已完成信息、反之亦然）：
    // - 下载中 = 活跃任务数 + 当前速度合计
    // - 已完成 = 已完成数 + 总大小合计
    // 计数口径 = should_show 全集（含 Failed 等 task_visibility 判定 +
    // 顶栏过滤词），卡数字与列表行数自洽，不再泄漏另一视图的信息
    int count = 0;
    uint64_t aggregate = 0;
    const bool downloading_view = (view_mode_ == DownloadViewMode::Downloading);

    for (auto it = task_records_.cbegin(); it != task_records_.cend(); ++it) {
        const auto& snap = it.value().snapshot;
        if (!should_show(snap)) {
            continue;
        }
        ++count;
        aggregate += downloading_view ? snap.speed : snap.total_bytes;
    }

    if (summary_value_first_) {
        summary_value_first_->setText(QString::number(count));
    }
    if (summary_value_second_) {
        summary_value_second_->setText(downloading_view ? format_speed(aggregate)
                                                        : format_bytes(aggregate));
    }

    // caption 随视图切换（标签构造期只建一次，文本在此统一更新）
    if (summary_caption_first_ && summary_caption_second_) {
        if (downloading_view) {
            summary_caption_first_->setText(tr("活跃任务"));
            summary_caption_second_->setText(tr("当前速度"));
        } else {
            summary_caption_first_->setText(tr("已完成"));
            summary_caption_second_->setText(tr("总大小"));
        }
    }
}

void DownloadPage::update_column_visibility()
{
    if (!task_table_) {
        return;
    }
    const bool completed = (view_mode_ == DownloadViewMode::Completed);
    const bool sharing = (view_mode_ == DownloadViewMode::Sharing);
    // UI-DL-007：已完成视图开放多选/全选（批量删除/彻底删除只作用于选中项），
    // Ctrl+A 原生生效；下载中视图保持单选（启停/取消按单任务语义）
    task_table_->setSelectionMode(completed ? QAbstractItemView::ExtendedSelection
                                            : QAbstractItemView::SingleSelection);
    // 已完成视图：进度（恒 100%）与状态（visible_in_completed 只收
    // Completed，状态恒「已完成」）都是无信息量噪音 → 隐藏；
    // 下载中视图：做种列恒空（做种任务只出现在已完成视图）→ 隐藏
    task_table_->setColumnHidden(kColProgress, completed || sharing);
    task_table_->setColumnHidden(kColStatus, completed);
    task_table_->setColumnHidden(kColSeed, !(completed || sharing));
    // 速度列两视图都显示，但语义不同：下载中=速度·剩余时间，已完成=完成时刻
    // （todo UI-DL-002/003；旧记录无完成时刻=空单元格）。表头与列宽随视图切换。
    task_table_->setHorizontalHeaderItem(
        kColSpeed, new QTableWidgetItem(completed ? tr("完成时间") : sharing ? tr("上传速度") : tr("速度")));
    // 完成时刻 12-05 07:30（11 字形 ≈92px + item 左右 padding 24px）在旧
    // 104/90px 下被省略（实测截帧），放宽到 128/120 保证短格式完整可见；
    // 完整时刻(含秒)在 tooltip
    task_table_->setColumnWidth(kColSpeed,
        completed ? (compact_task_table_ ? 120 : 128) : (compact_task_table_ ? 92 : 112));
    // 追加列两视图都显示，但语义不同：下载中=来源，已完成=保存位置。
    // 表头切换；内容由 rerender 重插行时按视图生成（set_view_mode 已清行重渲染）。
    task_table_->setHorizontalHeaderItem(
        kColExtra, new QTableWidgetItem(completed ? tr("保存位置") : tr("来源")));
}

void DownloadPage::fit_task_table()
{
    const int width = task_table_->viewport()->width();
    auto* header = task_table_->horizontalHeader();
    const bool compact = width < 820;
    if (compact != compact_task_table_) {
        compact_task_table_ = compact;
        const bool completed = view_mode_ == DownloadViewMode::Completed;
        task_table_->setColumnWidth(kColProgress, compact ? 106 : 128);
        task_table_->setColumnWidth(kColSize, compact ? 72 : 88);
        task_table_->setColumnWidth(kColSpeed,
            completed ? (compact ? 120 : 128) : (compact ? 92 : 112));
        task_table_->setColumnWidth(kColStatus, compact ? 64 : 76);
        task_table_->setColumnWidth(kColSeed, compact ? 114 : 150);
        task_table_->setColumnWidth(kColAction, compact ? 68 : 76);
        task_table_->setColumnWidth(kColExtra, compact ? 108 : 128);
        task_table_->setColumnWidth(kColNodes, compact ? 76 : 92);
    }
    const int other_width = header->length() - header->sectionSize(kColFilename);
    constexpr int min_title_width = 160;
    task_table_->setColumnWidth(kColFilename, std::max(min_title_width, width - other_width));
    const int scrollbar_height = header->length() > width
        ? task_table_->horizontalScrollBar()->sizeHint().height() : 0;
    task_table_->setMaximumHeight(header->sizeHint().height() +
        task_table_->verticalHeader()->length() + 2 * task_table_->frameWidth() + scrollbar_height);
}

void DownloadPage::update_empty_state()
{
    // 空态文案按视图区分（用户 bug 反馈：两个 tab 共用「还没有任务」）。
    // 构造早期 empty_state_title_ 尚未建立，title/body 指针判空兜底。
    if (empty_state_title_) {
        // 图标盘重取 pixmap（QLabel 存的是渲染快照；主题切换后经本函数
        // 随下一轮刷新换色）
        empty_state_icon_->setPixmap(
            icons::themed(icons::Id::Download, icons::ColorRole::Accent).pixmap(26, 26));
        if (view_mode_ == DownloadViewMode::Completed) {
            empty_state_title_->setText(tr("还没有已完成的任务"));
            empty_state_body_->setText(tr("完成的下载会出现在这里，可重新下载或打开文件目录。"));
        } else if (view_mode_ == DownloadViewMode::Sharing) {
            empty_state_title_->setText(tr("当前没有分享任务"));
            empty_state_body_->setText(tr("正在做种或向其他 peer 上传数据的任务会出现在这里。"));
        } else {
            empty_state_title_->setText(tr("还没有任务"));
            empty_state_body_->setText(tr("点击“新建下载”，或在顶部直接粘贴链接开始。"));
        }
    }

    // 三页栈互斥切换（页由 setup_ui 构建完成后才可达——构造早期防御）
    if (!content_stack_) {
        return;
    }
    const bool has_rows = task_table_->rowCount() > 0;
    bool has_nodes = false;
    for (int row = 0; row < task_table_->rowCount(); ++row) {
        const auto* nodes = task_table_->item(row, kColNodes);
        if (nodes && !nodes->text().isEmpty()) {
            has_nodes = true;
            break;
        }
    }
    task_table_->setColumnHidden(kColNodes, !has_nodes);
    fit_task_table();
    if (!has_rows) {
        content_stack_->setCurrentWidget(empty_page_);
    } else if (display_style_ == TaskDisplayStyle::Grid) {
        content_stack_->setCurrentWidget(grid_container_);
    } else {
        content_stack_->setCurrentWidget(table_page_);
    }
}


} // namespace falcon::desktop
