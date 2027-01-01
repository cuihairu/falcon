/**
 * @file download_page.cpp
 * @brief Download Page Implementation (Xunlei-style)
 * @author Falcon Team
 * @date 2026-04-15
 */

#include "download_page.hpp"
#include "services/task_order.hpp"
#include "services/task_visibility.hpp"
#include "services/download_queue_policy.hpp"
#include "services/completed_file_policy.hpp"
#include "utils/icon_utils.hpp"
#include "utils/elevation.hpp"
#include "utils/status_style.hpp"
#include "widgets/task_table_widget.hpp"
#include "widgets/ui_components.hpp"
#include "dialogs/connection_detail_dialog.hpp"

#include <QButtonGroup>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QLabel>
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
#include <set>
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
// Minimum empty-state card height: natural height (~90px) collapsed under resizing.
constexpr int kEmptyStateMinHeight = 232;

// Table column indices (aligned with create_task_table header order):
// Downloading hides the seeding column (always empty there); completed hides
// progress, speed and status (constant 100%/—/Completed; see update_column_visibility).
// Extra column kColExtra shows the URL host while downloading and the save location
// when completed; appended at the end so indices 0-6 stay stable for drag/context/persistence.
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
// Extra column kColNodes (todo UI-DL-004): protocol-level seed/peer counts,
// populated only for multi-source protocols; appended last to keep indices stable.
constexpr int kColNodes = 8;
constexpr int kColSource = 9;

/// Playable suffixes for streaming preview (shared with the My Resources page).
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
    if (text.isEmpty() && !snap.connection_rows.empty()) {
        text = QObject::tr("%1 个连接来源").arg(snap.connection_rows.size());
    }
    return text;
}


DownloadPage::DownloadPage(QWidget* parent)
    : QWidget(parent)
    , view_mode_(DownloadViewMode::Downloading)
    , header_layout_(nullptr)
    , more_button_(nullptr)
    , task_table_(nullptr)
    // Default to card view (B15); explicit switching is persisted through QSettings.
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

    // The content stack (empty/table/grid) always occupies the same stretch=1 area,
    // so switching between empty and populated states never changes the area height.
    // The table uses stretch=1 to keep the content height stable across task changes.
    // Table/grid pages must fill the stack height: without stretch, QScrollArea's
    // initial sizeHint is near zero and the grid viewport gets clipped.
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
    // The empty-state card fills the task area so the 232px minimum looks balanced at 720p;
    // shorter windows keep enough height, with symmetric stretch centering the content.
    empty_state_widget_->setMinimumHeight(kEmptyStateMinHeight);
    empty_state_widget_->setSizePolicy(QSizePolicy::Expanding,
                                       QSizePolicy::Expanding);
    elevation::apply(empty_state_widget_, elevation::Level::Popover);

    auto* layout = new QVBoxLayout(empty_state_widget_);
    layout->setContentsMargins(24, 36, 24, 36);
    layout->setSpacing(12);
    layout->addStretch(1);
    // Do not set AlignCenter on the layout: it shrinks labels to their sizeHint width,
    // causing wrapped body text to collapse into a narrow column. Center each label internally
    // and let the layout expand horizontally so body text wraps across the full card width.

    // UI-ELEVATION-001: rounded accent-soft icon disc instead of bare text.
    // Themed icons resolve current tokens; the disc uses QSS {{accent_soft}}.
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

    empty_state_actions_ = new QHBoxLayout();
    empty_state_actions_->setSpacing(10);
    empty_state_actions_->setContentsMargins(0, 0, 0, 0);
    empty_state_actions_->addStretch(1);
    empty_state_button_ = new QPushButton(tr("清除筛选"), empty_state_widget_);
    empty_state_button_->setObjectName("primaryButton");
    empty_state_button_->setCursor(Qt::PointingHandCursor);
    empty_state_button_->setMinimumWidth(140);
    empty_state_actions_->addWidget(empty_state_button_);
    empty_state_secondary_button_ = new QPushButton(tr("查看下载任务"), empty_state_widget_);
    empty_state_secondary_button_->setObjectName("secondaryButton");
    empty_state_secondary_button_->setCursor(Qt::PointingHandCursor);
    empty_state_secondary_button_->setMinimumWidth(140);
    empty_state_actions_->addWidget(empty_state_secondary_button_);
    empty_state_actions_->addStretch(1);
    empty_state_secondary_button_->hide();
    connect(empty_state_button_, &QPushButton::clicked, this, [this]() {
        if (empty_state_button_->text() == tr("清除筛选")) {
            state_buttons_->button(All)->setChecked(true);
            if (text_filter_.isEmpty()) rerender();
            else set_text_filter({});
        } else {
            emit new_task_requested();
        }
    });
    connect(empty_state_secondary_button_, &QPushButton::clicked, this, [this]() {
        if (empty_state_secondary_button_->text() == tr("资源搜索")) {
            emit discovery_requested();
        } else {
            set_view_mode(DownloadViewMode::Downloading);
        }
    });
    layout->addLayout(empty_state_actions_, 0);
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
    density_button_ = new QPushButton(tr("紧凑"), state_bar_);
    density_button_->setObjectName("downloadDensityButton");
    density_button_->setAccessibleName(tr("切换列表密度"));
    density_button_->setCheckable(true);
    connect(density_button_, &QPushButton::clicked, this, [this] {
        set_row_density(row_density_ == queue_policy::Density::Compact
                            ? queue_policy::Density::Comfortable
                            : queue_policy::Density::Compact);
    });
    bar->addWidget(density_button_);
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
        tr("标题"),       // ui-next prototype column label
        tr("进度"),
        tr("大小"),
        tr("速度/剩余"),  // speed/ETA while downloading; switches to completion time
        tr("状态"),
        tr("做种"),
        tr("操作"),
        tr("来源"),       // extra column; switches to save location when completed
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
    // Left-align both header and cells so they never drift apart.
    task_table_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    // Enable the context menu.
    task_table_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(task_table_, &QTableWidget::customContextMenuRequested,
            this, &DownloadPage::show_context_menu);

    // B18: double-clicking a completed task opens the file; downloading rows stay inert.
    connect(task_table_, &QTableWidget::cellDoubleClicked, this,
            [this](int row, int) {
                if (view_mode_ != DownloadViewMode::Completed) {
                    return;
                }
                if (const auto* record = record_at_row(row)) {
                    handle_completed_double_click(*record);
                }
            });

    // Drag reorder: apply the swap and suspend snapshot refresh during the session.
    connect(task_table_, &TaskTableWidget::reorderRequested,
            this, &DownloadPage::on_table_reorder);
    connect(task_table_, &TaskTableWidget::dragSessionChanged,
            this, &DownloadPage::on_drag_session);

    // Reorder visual columns while keeping logical indices used by drag and task updates.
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

    // Initial visibility (default Downloading view hides the seeding column).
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
    // Update column visibility before reinserting rows to avoid a brief wrong-column flash.
    update_column_visibility();

    // Clear and reload rows under the active filter.
    task_table_->setRowCount(0);
    row_by_task_id_.clear();
    rerender();

    // Sync sidebar highlight when the view mode actually changes.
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
    // Keep the downloading toolbar aligned with ui-next: filter, stats and view switch.
    // File operations live in the completed context menu; hide the toolbar button when empty.
    more_button_->setVisible(false);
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
    // Fallback: take the last URL path segment without the query string.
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
    // Suspend refresh during drag: rebuilding rows invalidates the drop target row,
    // then flush the latest snapshot once the drag session ends.
    if (drag_active_) {
        pending_tasks_ = tasks;
        has_pending_tasks_ = true;
        return;
    }

    // UI-DL-007: remember selection by id before refresh because row rebuilds invalidate indices,
    // preserving selection by task id; vanished tasks naturally drop out.
    const auto keep_selected_ids = selected_task_ids();

    // Rebuild the record table; removed tasks disappear.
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

    // Remove rows of vanished tasks.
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

    // Restore selection by id (row reordering is safe; vanished tasks are skipped).
    if (!keep_selected_ids.isEmpty() && task_table_->selectionModel()) {
        task_table_->selectionModel()->clearSelection();
        // Difference 42: programmatic reselect without current breaks the context-menu
        // batch-action check; set current to the first restored row first,
        // then reselect each row (setCurrentCell clears selection, so order matters).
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
    // Remove synthetic transfer rows before insertion: task insertion relies on task row indices,
    // and trailing transfer rows would push middle inserts down.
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

    // Refresh dynamic columns of visible rows (size/speed/status/progress).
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

    // Append device-transfer rows at the end (todo UI-D2D-001) after task rows settle,
    // so the two row-index maps stay independent.
    append_device_transfer_rows();

    // Refresh the grid view when it is active.
    if (display_style_ == TaskDisplayStyle::Grid) {
        sync_task_grid();
    }
    update_empty_state();
}

void DownloadPage::update_device_transfers(
    const std::vector<DeviceTransferSnapshot>& transfers)
{
    device_transfers_ = transfers;
    // Reattach via rerender: erase old transfer rows and reappend for the active view/filter.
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
    // Delete rows bottom-up to avoid index drift; task row indices stay stable.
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
        // Active rows belong to Downloading and terminal rows to Completed
        // (progress appears under the device-transfer category in the download list).
        const bool visible = view_mode_ == DownloadViewMode::Downloading
            ? active
            : view_mode_ == DownloadViewMode::Completed && !active;
        if (!visible || !row.name.contains(text_filter_, Qt::CaseInsensitive)) continue;
        if (active && state_buttons_->checkedId() != All &&
            state_buttons_->checkedId() != (row.status == "queued" ? Queued : Running)) continue;
        const int r = task_table_->rowCount();
        task_table_->insertRow(r);
        task_table_->setRowHeight(r, row_height_for_current_density());

        // Title (no task UserRole so the context menu takes the transfer branch).
        const QString device_tag = row.device_id.left(8);
        auto* name_item = new QTableWidgetItem(row.name);
        name_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        name_item->setToolTip(tr("设备间传输 · 对端 %1").arg(device_tag));
        task_table_->setItem(r, 0, name_item);

        // Progress (confirmed bytes for active rows; full for terminal rows).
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
        // Same column and shape as task rows: bar only, percentage in tooltip.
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

        task_table_->setItem(r, 5, new QTableWidgetItem(QString()));  // Seeding
        auto* extra_item = new QTableWidgetItem(tr("设备间传输"));
        extra_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        extra_item->setToolTip(tr("对端设备 %1").arg(row.device_id));
        task_table_->setItem(r, kColExtra, extra_item);
        task_table_->setItem(r, kColNodes, new QTableWidgetItem(QString()));

        // Action column left empty (cancel lives in the context menu).
        task_table_->setCellWidget(r, 6, new QWidget(this));

        transfer_id_by_row_.insert(r, row.id);
    }
}

void DownloadPage::set_row_density(queue_policy::Density density)
{
    if (row_density_ == density) return;
    row_density_ = density;
    if (density_button_) {
        density_button_->setChecked(density == queue_policy::Density::Compact);
        density_button_->setText(density == queue_policy::Density::Compact
                                     ? tr("舒适") : tr("紧凑"));
    }
    rerender();
    // Existing row heights are set on insertion; density changes must recompute every visible row,
    // otherwise switching back from compact leaves rows at 42px.
    for (auto it = row_by_task_id_.cbegin(); it != row_by_task_id_.cend(); ++it) {
        task_table_->setRowHeight(it.value(), row_height_for_current_density());
    }
    for (auto it = transfer_id_by_row_.cbegin(); it != transfer_id_by_row_.cend(); ++it) {
        task_table_->setRowHeight(it.key(), row_height_for_current_density());
    }
}

int DownloadPage::row_height_for_current_density() const
{
    const bool compact = queue_policy::prefer_compact_layout(
        task_table_->viewport()->width(), row_density_);
    return compact ? 42
                   : (view_mode_ == DownloadViewMode::Completed ? 53 : kRowHeight);
}

namespace {

queue_policy::RowStatus policy_status(falcon::TaskStatus status) {
    switch (status) {
        case falcon::TaskStatus::Preparing: return queue_policy::RowStatus::Preparing;
        case falcon::TaskStatus::Downloading: return queue_policy::RowStatus::Downloading;
        case falcon::TaskStatus::Paused: return queue_policy::RowStatus::Paused;
        case falcon::TaskStatus::Failed: return queue_policy::RowStatus::Failed;
        case falcon::TaskStatus::Completed: return queue_policy::RowStatus::Completed;
        default: return queue_policy::RowStatus::Other;
    }
}

} // namespace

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
    std::vector<queue_policy::Row> rows;
    rows.reserve(static_cast<std::size_t>(row_by_task_id_.size()));
    for (auto it = row_by_task_id_.cbegin(); it != row_by_task_id_.cend(); ++it) {
        const auto* record = record_by_id(it.key());
        if (record == nullptr) continue;
        queue_policy::Row row;
        row.id = static_cast<std::uint64_t>(it.key());
        row.status = policy_status(record->snapshot.status);
        row.filename = record->filename.toStdString();
        row.failure_reason = record->error_text.toStdString();
        row.has_checkpoint = record->snapshot.downloaded_bytes > 0u &&
                             record->snapshot.total_bytes > record->snapshot.downloaded_bytes;
        rows.push_back(std::move(row));
    }
    std::set<std::uint64_t> selected;
    for (const auto id : checked_tasks_) selected.insert(static_cast<std::uint64_t>(id));
    const auto pruned = queue_policy::prune_selection(selected, rows);
    checked_tasks_.clear();
    for (const auto id : pruned) checked_tasks_.insert(static_cast<qulonglong>(id));
    selected = pruned;

    const bool has_selection = !selected.empty();
    select_tasks_->setVisible(!rows.empty());
    select_tasks_->setText(has_selection
        ? tr("取消选择 %1").arg(selected.size())
        : tr("全选"));
    select_tasks_->setToolTip(has_selection
        ? tr("当前已勾选 %1 项，整批动作仅作用于可操作任务").arg(selected.size())
        : tr("勾选当前筛选下的全部任务；未勾选时动作作用于整批可操作任务"));
    const auto action_count_map = queue_policy::action_counts(rows, selected);
    for (auto& action : batch_actions_) {
        const auto policy_action =
            action.type == Batch::Pause   ? queue_policy::Action::Pause
            : action.type == Batch::Resume ? queue_policy::Action::Resume
            : action.type == Batch::Retry  ? queue_policy::Action::Retry
                                           : queue_policy::Action::Remove;
        const auto ids = queue_policy::actionable_ids(rows, selected, policy_action);
        action.ids.clear();
        for (const auto id : ids) action.ids.append(static_cast<falcon::TaskId>(id));
        action.button->setText(action.title + " " + QString::number(action.ids.size()));
        action.button->setToolTip(tr("实际可操作 %1 项").arg(action.ids.size()));
        action.button->setVisible(!action.ids.isEmpty());
    }
}

void DownloadPage::set_task_checked(qulonglong id, bool checked)
{
    if (!row_by_task_id_.contains(id) || checked_tasks_.contains(id) == checked) return;
    if (checked) checked_tasks_.insert(id);
    else checked_tasks_.remove(id);
    // Table and cards share checked_tasks_: card toggles sync the table row checkboxes,
    // keeping visual state aligned with actual batch targets after switching views.
    const QSignalBlocker blocker(task_table_);
    if (auto* item = task_table_->item(row_by_task_id_.value(id), kColFilename)) {
        item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
    }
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
    // Top-bar search filtering (single predicate shared by table and grid views).
    if (!text_filter_.isEmpty()
            && !filename_for(snapshot).contains(text_filter_, Qt::CaseInsensitive)) {
        return false;
    }

    switch (view_mode_) {
        case DownloadViewMode::Downloading:
            // Failed tasks stay in Downloading (see services/task_visibility.hpp):
            // they can be resumed, so hiding them from both views would make them vanish.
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

QString DownloadPage::completed_display_name(const TaskRecord& record) const
{
    if (view_mode_ != DownloadViewMode::Completed ||
        record.snapshot.output_path.empty()) {
        return record.filename;
    }
    std::vector<std::string> all_paths;
    all_paths.reserve(task_records_.size());
    for (const auto& item : task_records_) {
        if (!item.snapshot.output_path.empty()) {
            all_paths.push_back(item.snapshot.output_path);
        }
    }
    return QString::fromStdString(completed_file_policy::display_name(
        record.snapshot.output_path, all_paths));
}

QString DownloadPage::filename_display_text(const TaskRecord& record,
                                            bool compact) const
{
    const std::string failure = queue_policy::failure_summary(
        record.error_text.toStdString(),
        record.snapshot.downloaded_bytes > 0u &&
            record.snapshot.total_bytes > record.snapshot.downloaded_bytes);
    const QString display_name = completed_display_name(record);
    QString shown = QString::fromStdString(queue_policy::compact_label(
        display_name.toStdString(),
        compact ? queue_policy::Density::Compact : queue_policy::Density::Comfortable,
        34u));
    if (!failure.empty() && view_mode_ == DownloadViewMode::Downloading) {
        shown += QStringLiteral("\n") + QString::fromStdString(failure);
    }
    return shown;
}

QString DownloadPage::filename_tooltip_text(const TaskRecord& record) const
{
    const std::string failure = queue_policy::failure_summary(
        record.error_text.toStdString(),
        record.snapshot.downloaded_bytes > 0u &&
            record.snapshot.total_bytes > record.snapshot.downloaded_bytes);
    QString tooltip = completed_display_name(record) + QStringLiteral("\n") +
                      source_type(record.snapshot) + QStringLiteral("\n") +
                      QString::fromStdString(record.snapshot.url);
    if (view_mode_ == DownloadViewMode::Completed &&
        !record.snapshot.output_path.empty()) {
        // Full path available in tooltip (same as My Resources).
        tooltip += QStringLiteral("\n") +
                   QString::fromStdString(record.snapshot.output_path);
    }
    if (!failure.empty()) {
        tooltip += QStringLiteral("\n") + QString::fromStdString(failure);
    }
    return tooltip;
}

void DownloadPage::sync_task_row(const TaskRecord& record)
{
    const qulonglong key = static_cast<qulonglong>(record.snapshot.id);

    if (!should_show(record.snapshot)) {
        remove_task_row(key);
        return;
    }

    if (row_by_task_id_.contains(key)) {
        return;  // Row already exists; rerender updates dynamic columns.
    }

    // Locate the insertion point by display order: task_records_ is an unordered QHash,
    // so plain append would produce random row order on each rebuild.
    // Sort key = (order position, id): tasks absent from order go last, ascending by id.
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
    // A middle insert shifts later rows down by one (symmetric with remove_task_row).
    for (auto it = row_by_task_id_.begin(); it != row_by_task_id_.end(); ++it) {
        if (it.value() >= row) {
            it.value() += 1;
        }
    }
    const bool compact = queue_policy::prefer_compact_layout(
        task_table_->viewport()->width(), row_density_);
    task_table_->setRowHeight(row, row_height_for_current_density());
    row_by_task_id_.insert(key, row);

    // Filename (keep suffix in narrow windows; failure reason near it, source in tooltip).
    auto* name_item = new QTableWidgetItem(filename_display_text(record, compact));
    if (view_mode_ == DownloadViewMode::Downloading) {
        name_item->setCheckState(checked_tasks_.contains(key) ? Qt::Checked : Qt::Unchecked);
        name_item->setFlags(name_item->flags() | Qt::ItemIsUserCheckable);
    }
    name_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    name_item->setToolTip(filename_tooltip_text(record));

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

    // Size
    auto* size_item = new QTableWidgetItem(record.size_text);
    size_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    task_table_->setItem(row, 2, size_item);

    // Speed/ETA while downloading, completion time when completed.
    auto* speed_item = new QTableWidgetItem(speed_display_text(record.snapshot));
    speed_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    speed_item->setToolTip(speed_display_tooltip(record.snapshot));
    task_table_->setItem(row, 3, speed_item);

    // Status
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

    // Seeding (status · ratio · duration; uploaded/downloaded bytes in tooltip).
    auto* seed_item = new QTableWidgetItem(seed_column_text(record.snapshot));
    seed_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    if (!seed_item->text().isEmpty()) {
        seed_item->setToolTip(seed_column_tooltip(record.snapshot));
    }
    task_table_->setItem(row, 5, seed_item);

    // Extra column: URL host while downloading, save location when completed.
    auto* extra_item = new QTableWidgetItem(extra_column_text(record.snapshot));
    extra_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    extra_item->setToolTip(extra_item->text());
    task_table_->setItem(row, kColExtra, extra_item);

    // Extra column: protocol node counts (seeds · connections; empty for single-source).
    auto* nodes_item = new QTableWidgetItem(node_column_text(record.snapshot));
    nodes_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    task_table_->setItem(row, kColNodes, nodes_item);

    // Action buttons (iconic; pause/resume follows status, click dispatches by state).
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
        const QString folder_path = QFileInfo(record.save_path).absolutePath();
        auto* folder = ui::button(tr("打开文件夹"), host, "libraryGhostAction");
        folder->setObjectName("openCompletedButton");
        folder->setMinimumWidth(105);
        folder->setToolTip(tr("打开文件夹：%1").arg(folder_path));
        connect(folder, &QPushButton::clicked, this, [this, id] {
            if (const auto* current = record_by_id(id)) open_task_folder(current->save_path);
        });
        actions->addWidget(folder);

        auto* more = new QToolButton(host);
        more->setObjectName("completedMoreButton");
        more->setIcon(icons::themed(icons::Id::MoreHorizontal, icons::ColorRole::TextSecondary));
        more->setToolTip(tr("更多操作"));
        more->setAccessibleName(more->toolTip());
        more->setFixedSize(26, 26);
        more->setIconSize(QSize(15, 15));
        more->setCursor(Qt::PointingHandCursor);
        more->setPopupMode(QToolButton::InstantPopup);
        auto* menu = new QMenu(more);
        menu->setObjectName("completedMoreMenu");
        auto* copy_path = menu->addAction(tr("复制路径"));
        copy_path->setObjectName("copyCompletedPathAction");
        copy_path->setToolTip(record.save_path);
        connect(copy_path, &QAction::triggered, this, [this, id] {
            if (const auto* current = record_by_id(id)) {
                if (auto* clipboard = QApplication::clipboard()) {
                    clipboard->setText(current->save_path);
                }
            }
        });
        auto* publish = menu->addAction(tr("发布"));
        publish->setObjectName("publishCompletedAction");
        publish->setEnabled(!record.save_path.isEmpty());
        connect(publish, &QAction::triggered, this, [this, id] {
            if (const auto* current = record_by_id(id)) {
                const auto path = current->save_path;
                emit publish_requested(path);
            }
        });
        more->setMenu(menu);
        actions->addWidget(more);
        return host;
    }
    auto* source = ui::button(tr("来源"), host, "sourceAction");
    connect(source, &QPushButton::clicked, this, [this, id, source] {
        show_source(id, source->mapToGlobal(source->rect().bottomLeft()));
    });
    actions->addWidget(source);
    // ui-next streaming preview: inline Play for downloading media tasks (gated by the
    // settings toggle; partial files are handed to an external player).
    const bool active = record.snapshot.status == falcon::TaskStatus::Downloading
                        || record.snapshot.status == falcon::TaskStatus::Preparing;
    if (active
        && QSettings().value(QStringLiteral("playback/stream_enabled"), true).toBool()
        && stream_playable(QString::fromStdString(record.snapshot.output_path))) {
        // Prototype .btn.sm.play-btn: 14px icon plus the word Play.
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
        const bool compact = queue_policy::prefer_compact_layout(
            task_table_->viewport()->width(), row_density_);
        name_item->setText(filename_display_text(record, compact));
        name_item->setToolTip(filename_tooltip_text(record));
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
            // ui-next speed-cell subtitle: connection sources (N connections · Tracker/Peer/DHT/PEX).
            if (active) {
                if (const QString conn = conn_info_text(snap); !conn.isEmpty()) {
                    speed += "\n" + conn;
                }
            }
            speed_item->setText(speed);
            speed_item->setToolTip(active ? speed_display_text(snap) : speed_display_tooltip(snap));
            const ConnectionDetail detail = connection_detail_from_snapshot(snap, active);
            if (detail.mirror_count + detail.peer_count + detail.dht_count > 0) {
                auto* host = new QWidget(task_table_);
                host->setObjectName(QStringLiteral("tableConnChips"));
                auto* layout = new QHBoxLayout(host);
                layout->setContentsMargins(12, 2, 8, 2);
                layout->setSpacing(6);
                auto* speed_label = new QLabel(format_speed(snap.speed), host);
                speed_label->setTextFormat(Qt::PlainText);
                layout->addWidget(speed_label);
                const QString task_name = QString::fromStdString(snap.output_path);
                layout->addWidget(make_connection_chips(
                    detail, host,
                    [this, task_name, detail](ConnectionDetailDialog::Kind kind) {
                        open_connection_detail(kind, task_name, detail, this);
                    }), 1);
                const QString conn = conn_info_text(snap);
                host->setToolTip(remaining.isEmpty() ? conn
                                                     : remaining + QStringLiteral(" · ") + conn);
                // Clear the underlying item text so it cannot bleed through
                // the transparent cell widget.
                speed_item->setText(QString());
                task_table_->setCellWidget(row, kColSpeed, host);
            } else {
                task_table_->setCellWidget(row, kColSpeed, nullptr);
            }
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
    // Startup load may precede the first snapshot; rerender applies the order naturally.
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
    // Full row reinsertion (same as set_view_mode): in-place widget migration for
    // cell widgets (progress bars/action buttons) would be too invasive for the gain.
    task_table_->setRowCount(0);
    row_by_task_id_.clear();
    rerender();
}

void DownloadPage::update_column_visibility()
{
    if (!task_table_) {
        return;
    }
    const bool completed = (view_mode_ == DownloadViewMode::Completed);
    const bool sharing = (view_mode_ == DownloadViewMode::Sharing);
    // UI-DL-007: completed view enables multi-select/select-all for batch actions,
    // with native Ctrl+A; downloading stays single-select for per-task actions.
    task_table_->setSelectionMode(completed ? QAbstractItemView::ExtendedSelection
                                            : QAbstractItemView::SingleSelection);
    // Completed view: progress (always 100%) and status (visible_in_completed only yields
    // Completed) carry no information, so hide both;
    // Downloading: the seeding column is always empty, so hide it.
    task_table_->setColumnHidden(kColProgress, completed || sharing);
    task_table_->setColumnHidden(kColStatus, completed);
    task_table_->setColumnHidden(kColSeed, !(completed || sharing));
    task_table_->setColumnHidden(kColSource, !completed);
    task_table_->setColumnHidden(kColExtra, !completed && !sharing);
    task_table_->horizontalHeaderItem(kColFilename)->setText(completed ? tr("标题") : tr("文件名"));
    task_table_->horizontalHeaderItem(kColSpeed)->setText(
        completed ? tr("完成时间") : sharing ? tr("上传速度") : tr("速度"));
    task_table_->horizontalHeaderItem(kColExtra)->setText(completed ? tr("保存位置") : tr("来源"));
    task_table_->horizontalHeaderItem(kColSource)->setText(tr("来源"));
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
    width_for(kColProgress, compact ? 78 : 86);
    width_for(kColSize, completed ? (compact ? 70 : 90) : compact ? 130 : 140);
    const int speed_target = completed ? (compact ? 100 : 117)
                                       : (width >= 840 ? 246 : 108);
    width_for(kColSpeed, speed_target);
    width_for(kColStatus, compact ? 84 : 90);
    width_for(kColSeed, completed ? (compact ? 84 : 115) : compact ? 96 : 115);
    width_for(kColAction, completed ? (compact ? 140 : 148) : 118);
    width_for(kColExtra, completed ? (compact ? 84 : 137) : compact ? 96 : 116);
    width_for(kColNodes, 115);
    width_for(kColSource, completed ? (compact ? 64 : 92) : 92);
    const int other_width = header->length() - header->sectionSize(kColFilename);
    constexpr int min_title_width = 160;
    width_for(kColFilename, std::max(min_title_width, width - other_width));
}

void DownloadPage::update_empty_state()
{
    // Empty-state copy differs per view (bug fix: both tabs previously said the same thing).
    // Guard title/body pointers because construction may call this before they exist.
    if (empty_state_title_) {
        // Re-fetch the icon pixmap (QLabel caches a rendered snapshot; theme switches
        // recolor it on the next refresh through this function). The completed empty
        // state uses a check glyph instead of the generic download icon.
        const auto glyph = view_mode_ == DownloadViewMode::Completed
            ? icons::Id::CheckCircle
            : view_mode_ == DownloadViewMode::Sharing
                ? icons::Id::Upload
                : icons::Id::Download;
        empty_state_icon_->setPixmap(
            icons::themed(glyph, icons::ColorRole::Accent).pixmap(26, 26));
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

    // Mutually exclusive stack switching (defensive during early construction).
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
    const bool completed_view = view_mode_ == DownloadViewMode::Completed;
    bool has_completed_records = false;
    if (completed_view) {
        for (const auto& record : task_records_) {
            if (task_visibility::visible_in_completed(record.snapshot.status)) {
                has_completed_records = true;
                break;
            }
        }
    }
    const bool filtered = !text_filter_.isEmpty() ||
        (view_mode_ == DownloadViewMode::Downloading && state_buttons_->checkedId() != All);
    // UI-UX-003: completed empty state hides filter and file actions, keeping New Download only;
    // when records exist but the filter matches none, keep the filter with a Clear action.
    const bool completed_blank = completed_view && !has_completed_records;
    // F-03: an unfiltered empty download queue has no rows to filter, sort, or
    // inspect, so hide the toolbar and offer "New Download" / "Resource Search".
    const bool downloading_view = view_mode_ == DownloadViewMode::Downloading;
    const bool blank_downloads = downloading_view && !has_rows && !filtered;
    filter_edit_->setVisible(!completed_blank && !blank_downloads);
    state_bar_->setVisible(downloading_view && !blank_downloads);
    stats_button_->setVisible(downloading_view && !blank_downloads);
    grid_view_button_->parentWidget()->setVisible(downloading_view && !blank_downloads);
    more_button_->setVisible(!completed_blank && completed_view);
    empty_state_button_->setVisible(!has_rows);
    empty_state_secondary_button_->setVisible(!has_rows && (completed_blank || blank_downloads));
    if (completed_blank && !has_rows) {
        empty_state_title_->setText(tr("暂无完成记录"));
        empty_state_body_->setText(tr("下载完成后，可以在这里查看文件、打开所在文件夹或开始做种。"));
        empty_state_button_->setText(tr("新建下载"));
        empty_state_button_->setToolTip(tr("新建下载"));
        empty_state_secondary_button_->setText(tr("查看下载任务"));
        empty_state_secondary_button_->setToolTip(tr("查看下载任务"));
    } else if (blank_downloads) {
        empty_state_title_->setText(tr("还没有下载任务"));
        empty_state_body_->setText(tr("在顶部搜索框粘贴下载地址或磁力链接，按回车即可新建任务。"));
        empty_state_button_->setText(tr("新建下载"));
        empty_state_button_->setToolTip(tr("新建下载"));
        empty_state_secondary_button_->setText(tr("资源搜索"));
        empty_state_secondary_button_->setToolTip(tr("资源搜索"));
    } else if (completed_view && !has_rows && filtered) {
        empty_state_title_->setText(tr("没有匹配的任务"));
        empty_state_body_->setText(tr("请调整文件名筛选条件，或清除筛选查看全部完成记录。"));
        empty_state_button_->setText(tr("清除筛选"));
        empty_state_button_->setToolTip(tr("清除筛选"));
        empty_state_secondary_button_->setText(tr("查看下载任务"));
        empty_state_secondary_button_->setToolTip(tr("查看下载任务"));
    } else {
        empty_state_button_->setText(tr("清除筛选"));
        empty_state_button_->setToolTip(tr("清除筛选"));
        empty_state_secondary_button_->setText(tr("查看下载任务"));
        empty_state_secondary_button_->setToolTip(tr("查看下载任务"));
    }
    if (!has_rows && filtered) {
        empty_state_title_->setText(tr("没有匹配的任务"));
        empty_state_body_->setText(tr("请调整任务名称或状态筛选条件。"));
    }
    const auto primary_icon = empty_state_button_->text() == tr("新建下载")
        ? icons::themed(icons::Id::Plus, icons::ColorRole::AccentText)
        : QIcon();
    empty_state_button_->setIcon(primary_icon);
    empty_state_button_->setIconSize(primary_icon.isNull() ? QSize() : QSize(14, 14));
    const auto secondary_icon = empty_state_secondary_button_->text() == tr("资源搜索")
        ? icons::themed(icons::Id::Search, icons::ColorRole::Text)
        : empty_state_secondary_button_->text() == tr("查看下载任务")
            ? icons::themed(icons::Id::Download, icons::ColorRole::Text)
            : QIcon();
    empty_state_secondary_button_->setIcon(secondary_icon);
    empty_state_secondary_button_->setIconSize(
        secondary_icon.isNull() ? QSize() : QSize(14, 14));
    if (!has_rows) {
        content_stack_->setCurrentWidget(empty_page_);
    } else if (display_style_ == TaskDisplayStyle::Grid) {
        content_stack_->setCurrentWidget(grid_container_);
    } else {
        content_stack_->setCurrentWidget(table_page_);
    }
}


} // namespace falcon::desktop
