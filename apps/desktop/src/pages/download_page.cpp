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
#include "widgets/ui_components.hpp"

#include <QButtonGroup>
#include <QSignalBlocker>
#include <QCheckBox>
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
constexpr int kRowHeight = 56;
// 空态卡最小展示高度（用户 bug 反馈：自然高度 ~90px 塌缩挤压，给足 ≥200px）
constexpr int kEmptyStateMinHeight = 232;

// 表格列索引（与 create_task_table 的表头顺序对齐）：
// 下载中视图隐藏「做种」（本视图恒空），已完成视图隐藏「进度」「速度」「状态」
// （恒 100%/—/已完成，见 update_column_visibility）
// 追加列 kColExtra：下载中显示「来源」（URL 派生域名），已完成显示「保存位置」，
// 列名与内容随视图切换；追加在末尾保证原 0-6 列索引不变，拖拽/右键/持久化不受影响。
enum StateFilter { All, Running, Queued, Paused, Failed, StateCount };

StateFilter state_for(falcon::TaskStatus status)
{
    switch (status) {
    case falcon::TaskStatus::Pending: return Queued;
    case falcon::TaskStatus::Paused: return Paused;
    case falcon::TaskStatus::Failed: return Failed;
    default: return Running;
    }
}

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
constexpr int kColSource = 9;

/// 边下边播可播类型（视频/音频后缀，与我的资源页分类同口径）
bool stream_playable(const QString& path)
{
    const auto suffix = QFileInfo(path).suffix().toLower();
    static const QSet<QString> media = {
        QStringLiteral("mp4"), QStringLiteral("mkv"), QStringLiteral("avi"),
        QStringLiteral("mov"), QStringLiteral("wmv"), QStringLiteral("flv"),
        QStringLiteral("ts"), QStringLiteral("m3u8"), QStringLiteral("webm"),
        QStringLiteral("rmvb"), QStringLiteral("mpg"), QStringLiteral("m4v"),
        QStringLiteral("mp3"), QStringLiteral("flac"), QStringLiteral("aac"),
        QStringLiteral("wav"), QStringLiteral("ogg"), QStringLiteral("m4a"),
        QStringLiteral("ape"), QStringLiteral("wma"),
    };
    return media.contains(suffix);
}

} // namespace

QString conn_info_text(const falcon::daemon::rpc::TaskSnapshot& snap)
{
    if (snap.status != falcon::TaskStatus::Downloading
        && snap.status != falcon::TaskStatus::Preparing) {
        return {};
    }
    QString text;
    if (snap.num_connections.has_value()) {
        text = QObject::tr("%1 连接").arg(*snap.num_connections);
    }
    QStringList breakdown;
    if (snap.num_tracker.has_value()) {
        breakdown << QObject::tr("Tracker %1").arg(*snap.num_tracker);
    }
    if (snap.num_seeders.has_value()) {
        breakdown << QObject::tr("Peer %1").arg(*snap.num_seeders);
    }
    if (snap.num_dht.has_value()) {
        breakdown << QObject::tr("DHT %1").arg(*snap.num_dht);
    }
    if (snap.num_pex.has_value()) {
        breakdown << QObject::tr("PEX %1").arg(*snap.num_pex);
    }
    if (!breakdown.isEmpty()) {
        if (!text.isEmpty()) text += QStringLiteral(" · ");
        text += breakdown.join(QStringLiteral(" / "));
    }
    return text;
}


DownloadPage::DownloadPage(QWidget* parent)
    : QWidget(parent)
    , view_mode_(DownloadViewMode::Downloading)
    , header_layout_(nullptr)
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
    main_layout->setContentsMargins(24, 23, 24, 24);
    main_layout->setSpacing(15);

    create_header_bar();
    main_layout->addLayout(header_layout_);
    main_layout->addWidget(state_bar_);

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

    update_header_for_mode();
    update_filters();
    update_empty_state();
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

    empty_state_body_ = new QLabel(tr("点击顶部的“新建下载”，或在搜索框中粘贴下载链接。"), empty_state_widget_);
    empty_state_body_->setObjectName("emptyStateBody");
    empty_state_body_->setAlignment(Qt::AlignCenter);
    empty_state_body_->setWordWrap(true);
    layout->addWidget(empty_state_body_);

    empty_state_button_ = new QPushButton(tr("清除筛选"), empty_state_widget_);
    empty_state_button_->hide();
    empty_state_button_->setObjectName("primaryButton");
    empty_state_button_->setCursor(Qt::PointingHandCursor);
    empty_state_button_->setMinimumWidth(160);
    connect(empty_state_button_, &QPushButton::clicked, this, [this]() {
        state_buttons_->button(All)->setChecked(true);
        if (text_filter_.isEmpty()) rerender();
        else set_text_filter({});
    });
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

    filter_edit_ = new QLineEdit(this);
    filter_edit_->setObjectName("downloadFilter");
    filter_edit_->setPlaceholderText(tr("筛选任务名称"));
    filter_edit_->setAccessibleName(filter_edit_->placeholderText());
    filter_edit_->setClearButtonEnabled(true);
    filter_edit_->setFixedWidth(190);
    filter_edit_->setFixedHeight(32);
    connect(filter_edit_, &QLineEdit::textChanged, this, &DownloadPage::set_text_filter);
    header_layout_->addWidget(filter_edit_);
    stats_button_ = new QPushButton(tr("下载统计"), this);
    stats_button_->setObjectName("downloadBatchButton");
    connect(stats_button_, &QPushButton::clicked, this, &DownloadPage::stats_requested);
    header_layout_->addWidget(stats_button_);
    more_button_ = ui::button(tr("文件操作"), this);
    connect(more_button_, &QPushButton::clicked, this, &DownloadPage::on_more_options_clicked);
    header_layout_->addWidget(more_button_);

    auto* segmented = new QWidget(this);
    segmented->setObjectName("viewSegmented");
    auto* seg_layout = new QHBoxLayout(segmented);
    seg_layout->setContentsMargins(3, 3, 3, 3);
    seg_layout->setSpacing(0);
    auto* group = new QButtonGroup(segmented);

    grid_view_button_ = new QPushButton(tr("卡片"), segmented);
    table_view_button_ = new QPushButton(tr("列表"), segmented);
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

    state_bar_ = new QWidget(this);
    state_bar_->setObjectName("downloadFilterBar");
    auto* bar = new QHBoxLayout(state_bar_);
    bar->setContentsMargins(0, 1, 0, 0);
    bar->setSpacing(4);
    state_buttons_ = new QButtonGroup(this);
    for (int i = 0; i < StateCount; ++i) {
        auto* button = new QPushButton(state_bar_);
        // Download-only soft pill (.state); #downloadState stays shared by
        // the other pages' underline tabs (UIP-074).
        button->setObjectName("downloadFilterButton");
        button->setCheckable(true);
        button->setCursor(Qt::PointingHandCursor);
        state_buttons_->addButton(button, i);
        bar->addWidget(button);
    }
    state_buttons_->button(All)->setChecked(true);
    connect(state_buttons_, &QButtonGroup::idClicked, this, [this]() { rerender(); });
    bar->addStretch();
    select_tasks_ = new QPushButton(tr("全选"), state_bar_);
    select_tasks_->setObjectName("quietAction");
    connect(select_tasks_, &QPushButton::clicked, this, [this]() {
        if (checked_tasks_.isEmpty()) {
            for (auto id : row_by_task_id_.keys()) checked_tasks_.insert(id);
        } else {
            checked_tasks_.clear();
        }
        rerender();
    });
    bar->addWidget(select_tasks_);
    const auto add_action = [&](Batch type, const QString& title) {
        auto* button = ui::button(title, state_bar_);
        button->setProperty("action", static_cast<int>(type));
        batch_actions_.append(BatchAction{type, title, button, {}});
        connect(button, &QPushButton::clicked, this, [this, type] { run_batch(type); });
        bar->addWidget(button);
    };
    add_action(Batch::Pause, tr("暂停"));
    add_action(Batch::Resume, tr("继续"));
    add_action(Batch::Retry, tr("重试"));
    add_action(Batch::Remove, tr("移除"));
}

void DownloadPage::create_task_table()
{
    task_table_ = new TaskTableWidget(this);
    new ui::TableCorners(task_table_);
    task_table_->setColumnCount(10);
    task_table_->setHorizontalHeaderLabels({
        tr("标题"),       // 原型 ui-next 列名（原「文件名」）
        tr("进度"),
        tr("大小"),
        tr("速度/剩余"),  // 下载中=速度·剩余时间，已完成时表头切为「完成时间」
        tr("状态"),
        tr("做种"),
        tr("操作"),
        tr("来源"),       // 追加列，下载中=来源域名，已完成时表头切为「保存位置」
        tr("节点"),
        tr("下载来源")
    });

    task_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    task_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    task_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    task_table_->setShowGrid(false);
    task_table_->setAlternatingRowColors(false);
    task_table_->setWordWrap(false);
    task_table_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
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
    const int column_order[] = {kColFilename, kColSize, kColProgress, kColSource, kColSpeed,
                                kColStatus, kColSeed, kColExtra, kColNodes, kColAction};
    for (int visual = 0; visual < task_table_->columnCount(); ++visual) {
        header->moveSection(header->visualIndex(column_order[visual]), visual);
    }
    header->setMinimumSectionSize(48);
    header->setSectionResizeMode(kColFilename, QHeaderView::Fixed);
    task_table_->viewport()->installEventFilter(this);
    connect(task_table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (item->column() != kColFilename || !item->data(Qt::CheckStateRole).isValid()) return;
        set_task_checked(item->data(Qt::UserRole).toULongLong(), item->checkState() == Qt::Checked);
    });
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
    if (changed) {
        checked_tasks_.clear();
        state_buttons_->button(All)->setChecked(true);
        const QSignalBlocker blocker(filter_edit_);
        filter_edit_->clear();
        text_filter_.clear();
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
    grid_view_button_->parentWidget()->setVisible(downloads);
    // 下载中工具栏与 ui-next 原型保持一致，只保留筛选、统计和视图切换。
    // 文件操作属于已完成文件的上下文动作，不在下载中状态占用工具栏空间。
    more_button_->setVisible(completed);
    more_button_->setText(completed ? tr("文件操作") : QStringLiteral("⋯"));
    more_button_->setAccessibleName(completed ? tr("文件操作") : tr("更多任务操作"));
    more_button_->setToolTip(more_button_->accessibleName());
    state_bar_->setVisible(downloads);
    stats_button_->setVisible(downloads);
    page_title_label_->setText(completed ? tr("已完成") : sharing ? tr("上传任务") : tr("下载任务"));
    filter_edit_->setPlaceholderText(completed ? tr("筛选已完成文件") : tr("筛选任务名称"));
    filter_edit_->setAccessibleName(filter_edit_->placeholderText());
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

    update_filters();
    if (view_mode_ == DownloadViewMode::Downloading) {
        const QSignalBlocker blocker(task_table_);
        for (auto it = row_by_task_id_.cbegin(); it != row_by_task_id_.cend(); ++it) {
            auto* item = task_table_->item(it.value(), kColFilename);
            if (item) item->setCheckState(checked_tasks_.contains(it.key())
                ? Qt::Checked : Qt::Unchecked);
        }
    }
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
        if (!visible || !row.name.contains(text_filter_, Qt::CaseInsensitive)) continue;
        if (active && state_buttons_->checkedId() != All &&
            state_buttons_->checkedId() != (row.status == "queued" ? Queued : Running)) continue;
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

void DownloadPage::update_filters()
{
    if (view_mode_ != DownloadViewMode::Downloading) return;
    int counts[StateCount]{};
    for (const auto& task : task_records_) {
        if (!task_visibility::visible_in_downloading(task.snapshot.status) ||
            !task.filename.contains(text_filter_, Qt::CaseInsensitive)) continue;
        ++counts[All];
        ++counts[state_for(task.snapshot.status)];
    }
    const QString labels[] = {tr("全部"), tr("下载中"), tr("排队"), tr("已暂停"), tr("失败")};
    for (int i = 0; i < StateCount; ++i) {
        auto* button = state_buttons_->button(i);
        button->setText(labels[i] + " " + QString::number(counts[i]));
        button->setVisible(i != Queued || counts[i] || button->isChecked());
    }
    // Filtered-out tasks must never be targets of subsequent bulk actions.
    for (auto it = checked_tasks_.begin(); it != checked_tasks_.end();) {
        if (!row_by_task_id_.contains(*it)) it = checked_tasks_.erase(it);
        else ++it;
    }
    select_tasks_->setVisible(!row_by_task_id_.isEmpty());
    select_tasks_->setText(checked_tasks_.isEmpty() ? tr("全选")
        : tr("取消选择 %1").arg(checked_tasks_.size()));
    for (auto& action : batch_actions_) {
        action.ids.clear();
        for (auto it = row_by_task_id_.cbegin(); it != row_by_task_id_.cend(); ++it) {
            if (!checked_tasks_.isEmpty() && !checked_tasks_.contains(it.key())) continue;
            const auto* record = record_by_id(it.key());
            if (!record) continue;
            const auto status = record->snapshot.status;
            if ((action.type == Batch::Pause && (status == falcon::TaskStatus::Downloading ||
                                                status == falcon::TaskStatus::Preparing)) ||
                (action.type == Batch::Resume && status == falcon::TaskStatus::Paused) ||
                (action.type == Batch::Retry && status == falcon::TaskStatus::Failed) ||
                (action.type == Batch::Remove && !checked_tasks_.isEmpty())) {
                action.ids.append(record->snapshot.id);
            }
        }
        action.button->setText(action.title + " " + QString::number(action.ids.size()));
        action.button->setVisible(!action.ids.isEmpty());
    }
}

void DownloadPage::set_task_checked(qulonglong id, bool checked)
{
    if (!row_by_task_id_.contains(id) || checked_tasks_.contains(id) == checked) return;
    if (checked) checked_tasks_.insert(id);
    else checked_tasks_.remove(id);
    update_filters();
}

void DownloadPage::run_batch(Batch type)
{
    if (view_mode_ != DownloadViewMode::Downloading) return;
    // Each signal can synchronously refresh the task list. Freeze the targets first.
    QList<falcon::TaskId> ids;
    for (const auto& action : batch_actions_) {
        if (action.type == type) ids = action.ids;
    }
    if (ids.isEmpty()) return;
    if (type == Batch::Remove && QMessageBox::question(this, tr("移到回收站"),
            tr("将勾选的 %1 个任务移到回收站？").arg(ids.size()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    for (const auto id : ids) {
        if (type == Batch::Remove) emit remove_task_requested(id);
        else if (type == Batch::Pause) emit pause_requested(id);
        else emit resume_requested(id);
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
            return task_visibility::visible_in_downloading(snapshot.status) &&
                   (state_buttons_->checkedId() == All ||
                    state_buttons_->checkedId() == state_for(snapshot.status));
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
    task_table_->setRowHeight(row, view_mode_ == DownloadViewMode::Completed ? 53 : 56);
    row_by_task_id_.insert(key, row);

    // 文件名
    auto* name_item = new QTableWidgetItem(record.filename);
    if (view_mode_ == DownloadViewMode::Downloading) {
        name_item->setCheckState(checked_tasks_.contains(key) ? Qt::Checked : Qt::Unchecked);
        name_item->setFlags(name_item->flags() | Qt::ItemIsUserCheckable);
    }
    name_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    name_item->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(key));
    task_table_->setItem(row, 0, name_item);

    if (view_mode_ == DownloadViewMode::Downloading) {
        auto* cell = new QWidget(task_table_);
        auto* layout = new QVBoxLayout(cell);
        layout->setContentsMargins(12, 8, 12, 8);
        layout->setSpacing(4);
        layout->setAlignment(Qt::AlignVCenter);
        auto* percent = new QLabel(cell);
        percent->setObjectName("rowPercent");
        layout->addWidget(percent);
        auto* progress = new ui::ProgressBar(cell);
        progress->setObjectName("taskProgressBar");
        layout->addWidget(progress);
        task_table_->setCellWidget(row, kColProgress, cell);
    } else if (view_mode_ == DownloadViewMode::Completed) {
        auto* source = ui::button(source_type(record.snapshot), task_table_, "sourceAction");
        connect(source, &QPushButton::clicked, this, [this, source, key] {
            show_source(key, source->mapToGlobal(source->rect().bottomLeft()));
        });
        task_table_->setCellWidget(row, kColSource, source);
    }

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
    task_table_->setCellWidget(row, kColAction, task_actions(record, task_table_));
}

QString DownloadPage::volume_text(const TaskRecord& record)
{
    const auto& snap = record.snapshot;
    if (!snap.total_bytes) return snap.downloaded_bytes ? format_bytes(snap.downloaded_bytes) : record.size_text;
    return format_bytes(snap.downloaded_bytes) + " / " + record.size_text;
}

QString DownloadPage::status_text(const TaskRecord& record)
{
    if (record.snapshot.status != falcon::TaskStatus::Failed) return record.status_text;
    const auto detail = record.error_text.simplified();
    if (detail.contains("timeout", Qt::CaseInsensitive) ||
        detail.contains("timed out", Qt::CaseInsensitive) || detail.contains(tr("超时")))
        return tr("连接超时 ⓘ");
    return detail.isEmpty() ? record.status_text : tr("失败 ⓘ");
}

QString DownloadPage::source_type(const falcon::daemon::rpc::TaskSnapshot& snap)
{
    const QUrl url(QString::fromStdString(snap.url));
    if (url.scheme() == "magnet" || url.scheme() == "ed2k" || url.scheme() == "bt" ||
        snap.seed_total_size || snap.seeding_active || snap.num_seeders) return tr("P2P");
    if (url.scheme() == "p2sp") return QStringLiteral("P2SP");
    if (url.scheme() == "http" || url.scheme() == "https" || url.scheme() == "ftp" ||
        url.scheme() == "sftp") return tr("原站");
    return url.scheme().isEmpty() ? QStringLiteral("—") : url.scheme().toUpper();
}

void DownloadPage::show_source(qulonglong id, const QPoint& position)
{
    const auto* record = record_by_id(id);
    if (!record) return;
    const auto snap = record->snapshot;
    const auto url = QUrl(QString::fromStdString(snap.url));
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addSection(tr("下载来源"));
    const auto host = url.host().isEmpty() ? url.scheme() : url.host();
    menu->addAction(host.isEmpty() ? source_type(snap) : source_type(snap) + " · " + host)->setEnabled(false);
    const auto nodes = node_column_text(snap);
    if (!nodes.isEmpty()) menu->addAction(nodes)->setEnabled(false);
    if (snap.num_dht) menu->addAction(tr("DHT 节点 %1").arg(*snap.num_dht))->setEnabled(false);
    if (snap.num_tracker) menu->addAction(tr("Tracker 节点 %1").arg(*snap.num_tracker))->setEnabled(false);
    if (snap.num_pex) menu->addAction(tr("PEX 节点 %1").arg(*snap.num_pex))->setEnabled(false);
    menu->addSeparator();
    menu->addAction(tr("复制下载链接"), this, [this, snap] {
        copy_task_url(QString::fromStdString(snap.url));
    })->setEnabled(!snap.url.empty());
    menu->addAction(tr("文件详情"), this, [this, snap] { emit file_details_requested(snap); });
    menu->popup(position);
}

void DownloadPage::show_task_menu(qulonglong id, const QPoint& position)
{
    const auto* record = record_by_id(id);
    if (!record) return;
    QMenu* menu = display_style_ == TaskDisplayStyle::Grid
        ? build_grid_context_menu(record->snapshot, record->save_path)
        : build_task_context_menu(row_by_task_id_.value(id, -1));
    if (!menu) return;
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->popup(position);
}

QWidget* DownloadPage::task_actions(const TaskRecord& record, QWidget* parent)
{
    const auto id = record.snapshot.id;
    const bool completed = view_mode_ == DownloadViewMode::Completed;
    auto* host = new QWidget(parent);
    auto* actions = new QHBoxLayout(host);
    actions->setContentsMargins(0, 0, 0, 0);
    actions->setSpacing(4);
    actions->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    if (completed) {
        auto* folder = new QToolButton(host);
        folder->setObjectName("openCompletedButton");
        folder->setIcon(icons::themed(icons::Id::FolderOpen, icons::ColorRole::TextSecondary));
        folder->setAutoRaise(true);
        folder->setToolTip(tr("打开所在文件夹"));
        connect(folder, &QToolButton::clicked, this, [this, id] {
            if (const auto* current = record_by_id(id)) open_task_folder(current->save_path);
        });
        actions->addWidget(folder);
        auto* publish = ui::button(tr("发布"), host, "quietAction");
        publish->setEnabled(!record.save_path.isEmpty());
        connect(publish, &QPushButton::clicked, this, [this, id] {
            if (const auto* current = record_by_id(id)) {
                const auto path = current->save_path;
                emit publish_requested(path);
            }
        });
        actions->addWidget(publish);
        return host;
    }
    auto* source = ui::button(tr("来源"), host, "sourceAction");
    connect(source, &QPushButton::clicked, this, [this, id, source] {
        show_source(id, source->mapToGlobal(source->rect().bottomLeft()));
    });
    actions->addWidget(source);
    // ui-next 边下边播：下载中的音视频任务行内「播放」（受设置页
    // 「播放 · 边下边播」开关约束；半成品文件交给外部播放器）
    const bool active = record.snapshot.status == falcon::TaskStatus::Downloading
                        || record.snapshot.status == falcon::TaskStatus::Preparing;
    if (active
        && QSettings().value(QStringLiteral("playback/stream_enabled"), true).toBool()
        && stream_playable(QString::fromStdString(record.snapshot.output_path))) {
        // Prototype .btn.sm.play-btn: 14px icon plus the word 播放.
        auto* play = ui::button(tr("播放"), host, "smButton");
        play->setIcon(icons::themed(icons::Id::Play, icons::ColorRole::AccentText));
        play->setIconSize(QSize(14, 14));
        play->setToolTip(tr("边下边播 · 已下载 %1%")
                             .arg(qBound(0, qRound(record.snapshot.progress * 100.0), 100)));
        play->setAccessibleName(play->toolTip());
        connect(play, &QPushButton::clicked, this, [this, id] {
            if (const auto* current = record_by_id(id)) {
                emit play_requested(QString::fromStdString(current->snapshot.output_path));
            }
        });
        actions->addWidget(play);
    }
    auto* toggle = ui::button({}, host, "taskToggle");
    connect(toggle, &QPushButton::clicked, this, [this, id] {
        if (const auto* current = record_by_id(id)) pause_or_resume_task(id, current->snapshot.status);
    });
    actions->addWidget(toggle);
    auto* more = new QToolButton(host);
    more->setObjectName("cardActionButton");
    more->setIcon(icons::themed(icons::Id::MoreHorizontal, icons::ColorRole::TextSecondary));
    more->setToolTip(tr("更多操作"));
    more->setAccessibleName(more->toolTip());
    more->setFixedSize(26, 26);
    more->setIconSize(QSize(15, 15));
    more->setCursor(Qt::PointingHandCursor);
    connect(more, &QToolButton::clicked, this, [this, id, more] {
        show_task_menu(id, more->mapToGlobal(more->rect().bottomLeft()));
    });
    actions->addWidget(more);
    return host;
}

void DownloadPage::update_row_texts(int row, const TaskRecord& record)
{
    const auto& snap = record.snapshot;
    const int pct = qBound(0, qRound(snap.progress * 100.0), 100);

    if (auto* name_item = task_table_->item(row, 0)) {
        name_item->setText(record.filename);
        name_item->setToolTip(record.filename);
    }
    if (auto* size_item = task_table_->item(row, 2)) {
        size_item->setText(view_mode_ == DownloadViewMode::Downloading
            ? volume_text(record) : record.size_text);
        size_item->setToolTip(size_item->text());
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
            QString speed = active ? format_speed(snap.speed) : speed_display_text(snap);
            const auto remaining = remaining_time_text(snap);
            if (active && !remaining.isEmpty()) speed += "\n" + remaining;
            // ui-next 表格速度单元格副行：连接来源（N 连接 · Tracker/Peer/DHT/PEX）
            if (active) {
                if (const QString conn = conn_info_text(snap); !conn.isEmpty()) {
                    speed += "\n" + conn;
                }
            }
            speed_item->setText(speed);
            speed_item->setToolTip(active ? speed_display_text(snap) : speed_display_tooltip(snap));
        }
    }
    if (auto* status_item = task_table_->item(row, 4)) {
        status_item->setText(view_mode_ == DownloadViewMode::Sharing
            ? (snap.seeding_active ? tr("做种中") : tr("P2P 上传中"))
            : status_text(record));
        status_item->setToolTip(record.error_text);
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
    if (auto* widget = task_table_->cellWidget(row, kColProgress)) {
        auto* bar = static_cast<ui::ProgressBar*>(widget->findChild<QProgressBar*>());
        bar->setValue(pct);
        bar->set_status(snap.status);
        bar->setToolTip(QString::number(pct) + QLatin1Char('%'));
        widget->findChild<QLabel*>("rowPercent")->setText(bar->toolTip());
    }
    if (auto* actions = task_table_->cellWidget(row, kColAction)) {
        if (auto* toggle = actions->findChild<QPushButton*>("taskToggle")) {
            const bool active = snap.status == falcon::TaskStatus::Downloading ||
                                snap.status == falcon::TaskStatus::Preparing;
            toggle->setVisible(active || snap.status == falcon::TaskStatus::Paused ||
                               snap.status == falcon::TaskStatus::Failed);
            toggle->setText(active ? tr("暂停") : snap.status == falcon::TaskStatus::Failed
                                                 ? tr("重试") : tr("继续"));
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
        if (item && item->data(Qt::UserRole).isValid()) {
            ids.append(static_cast<falcon::TaskId>(
                item->data(Qt::UserRole).toULongLong()));
        }
    }
    return ids;
}

std::function<bool(const QString&, int)> DownloadPage::remove_to_trash_confirm_hook_;

void DownloadPage::set_remove_to_trash_confirm_for_test(
    std::function<bool(const QString& prompt, int count)> hook)
{
    remove_to_trash_confirm_hook_ = std::move(hook);
}

void DownloadPage::context_remove_to_trash(qulonglong menu_task_id)
{
    // UIP-068: when context target is in checked set with count > 1 -> apply to whole checked set;
    // when row outside checked set (or checked count <= 1) -> clear old checks and confirm only right-click row
    QList<falcon::TaskId> ids;
    if (checked_tasks_.size() > 1 && checked_tasks_.contains(menu_task_id)) {
        for (const auto id : checked_tasks_) ids.append(static_cast<falcon::TaskId>(id));
    } else {
        if (!checked_tasks_.isEmpty()) {
            checked_tasks_.clear();
            update_filters();
        }
        ids.append(static_cast<falcon::TaskId>(menu_task_id));
    }
    confirm_remove_to_trash(ids);
}

void DownloadPage::confirm_remove_to_trash(const QList<falcon::TaskId>& ids)
{
    if (ids.isEmpty()) return;
    const QString prompt = tr("移到回收站（%1 项，7 天内可还原）").arg(ids.size());
    bool confirmed = false;
    if (remove_to_trash_confirm_hook_) {
        confirmed = remove_to_trash_confirm_hook_(prompt, ids.size());
    } else {
        confirmed = QMessageBox::warning(this, tr("移到回收站"), prompt,
                                         QMessageBox::Yes | QMessageBox::No,
                                         QMessageBox::No) == QMessageBox::Yes;
    }
    if (!confirmed) return;
    for (const auto id : ids) emit remove_task_requested(id);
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
    // （点击或 Tab 聚焦，FocusRing 绘制外圈）；不吞事件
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
        {"Ctrl+A", [this]() {
            if (view_mode_ == DownloadViewMode::Completed) select_all_completed_tasks();
            else if (view_mode_ == DownloadViewMode::Downloading) {
                for (auto id : row_by_task_id_.keys()) checked_tasks_.insert(id);
                rerender();
            }
        }},
        {"Esc", [this]() {
            if (!checked_tasks_.isEmpty()) {
                checked_tasks_.clear();
                rerender();
            } else {
                task_table_->clearSelection();
            }
        }},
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
            if (!checked_tasks_.isEmpty()) {
                run_batch(Batch::Remove);
            } else if (display_style_ == TaskDisplayStyle::Table && !selected_task_ids().isEmpty()) {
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
    task_table_->setColumnHidden(kColSource, !completed);
    task_table_->setColumnHidden(kColExtra, !completed && !sharing);
    task_table_->horizontalHeaderItem(kColFilename)->setText(completed ? tr("标题") : tr("文件名"));
    task_table_->horizontalHeaderItem(kColSpeed)->setText(
        completed ? tr("完成时间") : sharing ? tr("上传速度") : tr("速度"));
    task_table_->horizontalHeaderItem(kColExtra)->setText(completed ? tr("保存位置") : tr("来源"));
}

void DownloadPage::fit_task_table()
{
    const int width = task_table_->viewport()->width();
    auto* header = task_table_->horizontalHeader();
    const bool compact = width < 820;
    const bool completed = view_mode_ == DownloadViewMode::Completed;
    const auto width_for = [&](int column, int target) {
        if (!task_table_->isColumnHidden(column) && header->sectionSize(column) != target)
            task_table_->setColumnWidth(column, target);
    };
    width_for(kColProgress, compact ? 78 : 96);
    width_for(kColSize, completed ? 90 : compact ? 135 : 155);
    width_for(kColSpeed, completed ? 117 : compact ? 100 : 108);
    width_for(kColStatus, compact ? 84 : 100);
    width_for(kColSeed, compact ? 96 : 115);
    width_for(kColAction, completed ? 100 : 141);
    width_for(kColExtra, compact ? 96 : 137);
    width_for(kColNodes, 115);
    width_for(kColSource, 92);
    const int other_width = header->length() - header->sectionSize(kColFilename);
    constexpr int min_title_width = 160;
    width_for(kColFilename, std::max(min_title_width, width - other_width));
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
            empty_state_body_->setText(tr("点击顶部的“新建下载”，或在搜索框中粘贴下载链接。"));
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
    // UIP-072: the completed table stays at the prototype's 7 columns — the
    // node count column only belongs to the downloading view.
    task_table_->setColumnHidden(
        kColNodes, view_mode_ != DownloadViewMode::Downloading || !has_nodes
                       || task_table_->viewport()->width() < 1040);
    fit_task_table();
    const bool filtered = !text_filter_.isEmpty() ||
        (view_mode_ == DownloadViewMode::Downloading && state_buttons_->checkedId() != All);
    empty_state_button_->setVisible(filtered);
    if (!has_rows && filtered) {
        empty_state_title_->setText(tr("没有匹配的任务"));
        empty_state_body_->setText(tr("请调整任务名称或状态筛选条件。"));
    }
    if (!has_rows) {
        content_stack_->setCurrentWidget(empty_page_);
    } else if (display_style_ == TaskDisplayStyle::Grid) {
        content_stack_->setCurrentWidget(grid_container_);
    } else {
        content_stack_->setCurrentWidget(table_page_);
    }
}


} // namespace falcon::desktop
