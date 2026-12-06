/**
 * @file download_page_grid.cpp
 * @brief Download Page Implementation (Xunlei-style)
 * @author Falcon Team
 * @date 2026-04-15
 */

#include "download_page.hpp"
#include "dialogs/link_favorites_dialog.hpp"
#include "services/extraction_service.hpp"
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
#include <QKeySequence>
#include <QDesktopServices>
#include <QApplication>
#include <QClipboard>
#include <QScrollArea>
#include <QFrame>
#include <QFileInfo>
#include <QUrl>
#include <QSet>
#include <QStringList>
#include <QSettings>
#include <QPushButton>
#include <QToolButton>
#include <algorithm>
#include <limits>

namespace falcon::desktop {

namespace {
constexpr int kRowHeight = 56;
constexpr int kTaskCardMinWidth = 230;
// 紧凑横条标准（用户 bug 反馈）：hero 与统计卡固定高度，纵向空白不随窗口拉伸
constexpr int kHeroHeight = 78;
constexpr int kSummaryCardHeight = 72;
// 空态卡最小展示高度（用户 bug 反馈：自然高度 ~90px 塌缩挤压，给足 ≥200px）
constexpr int kEmptyStateMinHeight = 232;

// 表格列索引（与 create_task_table 的表头顺序对齐）：
// 下载中视图隐藏「做种」（本视图恒空），已完成视图隐藏「进度」「速度」（恒 100%/—）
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

// 快照状态 → 界面中文文案（引擎状态名不外露）
QString status_display_text(falcon::TaskStatus status)
{
    switch (status) {
        case falcon::TaskStatus::Pending:    return QObject::tr("等待中");
        case falcon::TaskStatus::Preparing:  return QObject::tr("准备中");
        case falcon::TaskStatus::Downloading: return QObject::tr("下载中");
        case falcon::TaskStatus::Paused:     return QObject::tr("已暂停");
        case falcon::TaskStatus::Completed:  return QObject::tr("已完成");
        case falcon::TaskStatus::Failed:     return QObject::tr("失败");
        case falcon::TaskStatus::Cancelled:  return QObject::tr("已取消");
    }
    return QObject::tr("未知");
}
} // namespace

void DownloadPage::create_task_grid()
{
    // 创建网格容器
    grid_container_ = new QWidget(this);

    auto* container_layout = new QVBoxLayout(grid_container_);
    container_layout->setContentsMargins(0, 0, 0, 0);
    container_layout->setSpacing(0);

    // 创建滚动区域
    grid_scroll_area_ = new QScrollArea(grid_container_);
    grid_scroll_area_->setWidgetResizable(true);
    grid_scroll_area_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    grid_scroll_area_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    grid_scroll_area_->setObjectName("gridScrollArea");

    // 创建网格内容 widget
    grid_widget_ = new QWidget(grid_scroll_area_);
    grid_layout_ = new QGridLayout(grid_widget_);
    grid_layout_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    grid_layout_->setSpacing(12);
    grid_layout_->setContentsMargins(0, 0, 0, 4);

    grid_scroll_area_->setWidget(grid_widget_);
    grid_scroll_area_->viewport()->installEventFilter(this);
    container_layout->addWidget(grid_scroll_area_);

    // 启用右键菜单
    grid_widget_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(grid_widget_, &QWidget::customContextMenuRequested,
            this, &DownloadPage::show_grid_context_menu);
}

void DownloadPage::set_display_style(TaskDisplayStyle style)
{
    downloading_display_style_ = style;
    if (view_mode_ == DownloadViewMode::Completed) {
        grid_view_button_->setChecked(style == TaskDisplayStyle::Grid);
        table_view_button_->setChecked(style == TaskDisplayStyle::Table);
        emit display_style_changed(style == TaskDisplayStyle::Grid);
        return;
    }
    if (display_style_ == style) {
        return;
    }

    display_style_ = style;

    rerender();

    grid_view_button_->setChecked(display_style_ == TaskDisplayStyle::Grid);
    table_view_button_->setChecked(display_style_ == TaskDisplayStyle::Table);

    // 手动切换记忆：MainWindow 落 QSettings 并同步设置页（首次/无记录默认卡片）
    emit display_style_changed(display_style_ == TaskDisplayStyle::Grid);
}

void DownloadPage::set_text_filter(const QString& text)
{
    if (text_filter_ == text) {
        return;
    }
    text_filter_ = text;

    // rerender 内部 sync_task_row 按 should_show 双向增删行;
    // 网格视图在其尾部统一 sync_task_grid
    rerender();
}

void DownloadPage::toggle_display_style()
{
    set_display_style(display_style_ == TaskDisplayStyle::Table
                          ? TaskDisplayStyle::Grid
                          : TaskDisplayStyle::Table);
}

void DownloadPage::show_grid_context_menu(const QPoint& pos)
{
    // 找到点击的任务卡片
    QWidget* clicked_widget = grid_widget_->childAt(pos);
    if (!clicked_widget) {
        return;
    }

    // 从 widget 的 property 获取任务 ID
    QVariant task_id_var = clicked_widget->property("taskId");
    if (!task_id_var.isValid()) {
        // 尝试从父 widget 获取
        if (clicked_widget->parentWidget()) {
            task_id_var = clicked_widget->parentWidget()->property("taskId");
        }
    }

    if (!task_id_var.isValid()) {
        return;
    }

    const auto* record = record_by_id(task_id_var.toULongLong());
    if (!record) {
        return;
    }

    const auto& snapshot = record->snapshot;

    QMenu menu(this);

    // 根据任务状态显示不同菜单项
    const auto status = snapshot.status;

    // 暂停/继续（菜单项与 Ctrl+P 快捷键共用 pause_or_resume_task，todo UI-DL-012）
    if (status == falcon::TaskStatus::Downloading ||
        status == falcon::TaskStatus::Preparing) {
        auto* pause_action = menu.addAction(tr("暂停"));
        pause_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+P")));
        connect(pause_action, &QAction::triggered, this,
                [this, id = snapshot.id, status]() {
                    pause_or_resume_task(id, status);
                });
    } else if (status == falcon::TaskStatus::Paused ||
               status == falcon::TaskStatus::Failed) {
        auto* resume_action = menu.addAction(tr("继续"));
        resume_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+P")));
        connect(resume_action, &QAction::triggered, this,
                [this, id = snapshot.id, status]() {
                    pause_or_resume_task(id, status);
                });
    }

    // 停止做种(同 show_context_menu)
    if (snapshot.seeding_active) {
        auto* stop_seed_action = menu.addAction(tr("停止做种"));
        connect(stop_seed_action, &QAction::triggered, this,
                [this, id = snapshot.id]() { emit stop_seeding_requested(id); });
    }

    menu.addSeparator();

    // 按值捕获快照内容，理由同 show_context_menu（B18: 打开文件/文件夹
    // 统一走 open_completed_target，路径缺失明确提示）
    const QString save_path_for_open = record->save_path;
    if (snapshot.status == falcon::TaskStatus::Completed) {
        // 菜单项与 Return 快捷键共用 open_task_file（todo UI-DL-012）
        auto* open_file_action = menu.addAction(tr("打开文件"));
        open_file_action->setShortcut(QKeySequence(QStringLiteral("Return")));
        connect(open_file_action, &QAction::triggered, this,
                [this, save_path_for_open]() {
                    open_task_file(save_path_for_open);
                });

        // UI-DL-006: 重命名（与表格菜单同款；磁盘与任务记录同步）
        const auto rename_task_id = snapshot.id;
        const QString current_name =
            QFileInfo(QString::fromStdString(snapshot.output_path)).fileName();
        auto* rename_action = menu.addAction(tr("重命名"));
        rename_action->setShortcut(QKeySequence(QStringLiteral("F2")));
        connect(rename_action, &QAction::triggered, this,
                [this, rename_task_id, current_name]() {
                    request_task_rename(rename_task_id, current_name);
                });

        // F-DL-EXTRACT: 「解压到…」+「自动解压」子菜单（与表格菜单同款，
        // libarchive 未接入整组隐藏）
        const QString output_for_extract =
            QString::fromStdString(snapshot.output_path);
        if (DownloadPage::archive_extractable(output_for_extract)) {
            auto* extract_action = menu.addAction(tr("解压到…"));
            connect(extract_action, &QAction::triggered, this,
                    [this, output_for_extract]() {
                        extract_completed_archive(output_for_extract);
                    });

            const auto extract_task_id = snapshot.id;
            const QString gid_for_menu =
                QString::number(static_cast<qulonglong>(extract_task_id));
            auto* auto_menu = menu.addMenu(tr("自动解压"));
            const QString current_override =
                ExtractionService::task_auto_override(gid_for_menu);
            auto add_override = [&](const QString& text, const QString& mode) {
                auto* action = auto_menu->addAction(text);
                action->setCheckable(true);
                action->setChecked(current_override == mode);
                connect(action, &QAction::triggered, this,
                        [this, extract_task_id, mode]() {
                            emit auto_extract_override_requested(
                                QString::number(static_cast<qulonglong>(
                                    extract_task_id)),
                                mode);
                        });
            };
            add_override(tr("总是解压"), QStringLiteral("always"));
            add_override(tr("从不解压"), QStringLiteral("never"));
            add_override(tr("跟随全局"), QString());
        }
    }
    auto* open_dir_action = menu.addAction(tr("打开文件夹"));
    open_dir_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+E")));
    // 菜单项与 Ctrl+E 快捷键共用 open_task_folder（todo UI-DL-012）
    connect(open_dir_action, &QAction::triggered, this,
            [this, save_path_for_open]() {
                open_task_folder(save_path_for_open);
            });

    const QString url_for_copy = QString::fromStdString(record->snapshot.url);
    auto* copy_url_action = menu.addAction(tr("复制下载链接"));
    copy_url_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+C")));
    // 菜单项与 Ctrl+C 快捷键共用 copy_task_url（todo UI-DL-012）
    connect(copy_url_action, &QAction::triggered, this,
            [this, url_for_copy]() { copy_task_url(url_for_copy); });

    // ui-next 屏3/25（网格视图）：文件详情 / 收藏 / 添加到云盘 / 移动文件到 / 彻底删除
    const falcon::daemon::rpc::TaskSnapshot snapshot_for_menu = snapshot;
    const auto menu_task_id_for_detail = snapshot.id;

    auto* detail_action = menu.addAction(tr("文件详情"));
    detail_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+I")));
    connect(detail_action, &QAction::triggered, this, [this, snapshot_for_menu]() {
        emit file_details_requested(snapshot_for_menu);
    });

    auto* favorite_action = menu.addAction(tr("收藏至收藏夹"));
    connect(favorite_action, &QAction::triggered, this, [this, save_path_for_open]() {
        toggle_favorite(save_path_for_open);
    });

    auto* add_cloud_action = menu.addAction(tr("添加到云盘"));
    add_cloud_action->setEnabled(status == falcon::TaskStatus::Completed);
    add_cloud_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+Y")));
    connect(add_cloud_action, &QAction::triggered, this,
            [this, save_path_for_open]() {
                emit add_to_cloud_requested(save_path_for_open);
            });

    // 链接收藏库（todo UI-DL-010）：收藏任务来源链接，跨重启保持
    auto* favorite_link_action = menu.addAction(tr("收藏此链接"));
    favorite_link_action->setEnabled(!snapshot_for_menu.url.empty());
    connect(favorite_link_action, &QAction::triggered, this,
            [snapshot_for_menu]() {
                LinkFavoritesDialog::add_favorite(
                    QString::fromStdString(snapshot_for_menu.url));
            });

    // 移动文件到（todo UI-DL-009）：子菜单列预设目录，真正的移动动作——
    // 磁盘移动（跨卷 copy+删除 回退）+ 任务路径同步更新。同目录移动 =
    // 目标已存在，无意义，预设目录不含 current_dir
    auto* move_menu = menu.addMenu(tr("移动文件到"));
    const QString current_dir = QFileInfo(record->save_path).absolutePath();
    const QStringList dirs = { current_dir + QStringLiteral("/Software"),
                               current_dir + QStringLiteral("/ISO") };
    for (const QString& dir : dirs) {
        auto* dir_action = move_menu->addAction(dir);
        connect(dir_action, &QAction::triggered, this,
                [this, menu_task_id_for_detail, dir]() {
                    emit move_task_requested(
                        static_cast<falcon::TaskId>(menu_task_id_for_detail),
                        dir);
                });
    }

    auto* purge_action = menu.addAction(tr("彻底删除"));
    purge_action->setEnabled(view_mode_ == DownloadViewMode::Completed);
    purge_action->setShortcut(QKeySequence(QStringLiteral("Shift+Del")));
    connect(purge_action, &QAction::triggered, this, [this, menu_task_id_for_detail]() {
        confirm_task_purge({menu_task_id_for_detail});
    });

    menu.addSeparator();

    // 优先级子菜单
    auto* priority_menu = menu.addMenu(tr("优先级"));
    const auto current_priority = snapshot.priority;
    const auto task_id = snapshot.id;

    auto add_priority_action = [this, priority_menu, task_id, current_priority](
                                   const char* label_text, falcon::TaskPriority priority) {
        auto* action = priority_menu->addAction(tr(label_text));
        action->setCheckable(true);
        action->setChecked(current_priority == priority);
        connect(action, &QAction::triggered, this, [this, task_id, priority]() {
            emit priority_changed(task_id, priority);
        });
    };
    add_priority_action("低", falcon::TaskPriority::Low);
    add_priority_action("普通", falcon::TaskPriority::Normal);
    add_priority_action("高", falcon::TaskPriority::High);
    add_priority_action("紧急", falcon::TaskPriority::Critical);

    menu.addSeparator();

    // 删除任务
    auto* delete_action = menu.addAction(tr("删除任务"));
    delete_action->setShortcut(QKeySequence(QStringLiteral("Del")));
    connect(delete_action, &QAction::triggered, this, [this, id = snapshot.id]() {
        emit remove_task_requested(id);
    });

    menu.exec(grid_widget_->mapToGlobal(pos));
}

void DownloadPage::sync_task_grid()
{
    // 清空现有网格内容
    while (grid_layout_->count() > 0) {
        auto* item = grid_layout_->takeAt(0);
        if (auto* card = item->widget()) {
            card->hide();
            card->deleteLater();
        }
        delete item;
    }

    grid_columns_ = 0;

    // QHash 迭代无序——按手动排序（order 位置, id）保证卡片顺序稳定，
    // 与表格视图共用同一 task_order_（空序退化为 id 升序）
    std::vector<falcon::TaskId> id_list;
    id_list.reserve(static_cast<std::size_t>(task_records_.size()));
    for (auto it = task_records_.cbegin(); it != task_records_.cend(); ++it) {
        id_list.push_back(static_cast<falcon::TaskId>(it.key()));
    }
    const std::vector<falcon::TaskId> sorted_ids = task_order::sort_ids(task_order_, id_list);

    for (const falcon::TaskId id : sorted_ids) {
        const TaskRecord& record = task_records_[static_cast<qulonglong>(id)];
        if (!should_show(record.snapshot)) {
            continue;
        }

        auto* card = create_task_card(record);
        card->setProperty("taskId", QVariant::fromValue<qulonglong>(id));
        grid_layout_->addWidget(card, grid_layout_->count(), 0);
    }
    reflow_task_grid();
}

void DownloadPage::reflow_task_grid()
{
    const int width = grid_scroll_area_->viewport()->width();
    const int gap = grid_layout_->horizontalSpacing();
    const int columns = std::max(1, (width + gap) / (kTaskCardMinWidth + gap));

    if (columns != grid_columns_) {
        QList<QWidget*> cards;
        cards.reserve(grid_layout_->count());
        while (auto* item = grid_layout_->takeAt(0)) {
            cards.append(item->widget());
            delete item;
        }
        grid_columns_ = columns;
        for (int i = 0; i < cards.size(); ++i) {
            grid_layout_->addWidget(cards.at(i), i / columns, i % columns);
        }
    }

    const int available = width - (columns - 1) * gap;
    for (int i = 0; i < grid_layout_->count(); ++i) {
        auto* card = grid_layout_->itemAt(i)->widget();
        const int extra = (i % columns) < (available % columns) ? 1 : 0;
        card->setFixedWidth(std::max(1, available / columns + extra));
    }
}

QWidget* DownloadPage::create_task_card(const TaskRecord& record)
{
    const auto& snap = record.snapshot;

    auto* card = new QWidget(grid_widget_);
    card->setObjectName("taskCard");
    card->setFixedHeight(140);
    elevation::apply(card, elevation::Level::Card);

    auto* card_layout = new QVBoxLayout(card);
    card_layout->setContentsMargins(14, 13, 14, 13);
    card_layout->setSpacing(8);

    // 文件名(字号/字重由 QSS #cardFileName 统一管控)
    auto* name_label = new QLabel(record.filename, card);
    name_label->setObjectName("cardFileName");
    name_label->setWordWrap(true);
    name_label->setFixedHeight(34);
    name_label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    name_label->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    name_label->setToolTip(record.filename);
    card_layout->addWidget(name_label);

    // 进度条
    auto* progress_bar = new QProgressBar(card);
    progress_bar->setObjectName("cardProgressBar");
    progress_bar->setRange(0, 100);
    progress_bar->setTextVisible(false);
    progress_bar->setFixedHeight(6);
    progress_bar->setProperty("failed", snap.status == falcon::TaskStatus::Failed);
    progress_bar->setValue(std::max(0, std::min(100, static_cast<int>(snap.progress * 100.0))));
    card_layout->addWidget(progress_bar);

    // 信息行
    auto* info_layout = new QHBoxLayout();
    info_layout->setSpacing(8);

    auto* size_label = new QLabel(record.size_text, card);
    size_label->setObjectName("cardInfoLabel");
    size_label->setMinimumWidth(72);
    info_layout->addWidget(size_label);

    const QString seed_summary = seed_column_text(snap);
    const bool active = snap.status == falcon::TaskStatus::Downloading ||
                        snap.status == falcon::TaskStatus::Preparing;
    auto* speed_label = new QLabel(seed_summary.isEmpty()
        ? (active ? format_speed(snap.speed) : speed_display_text(snap))
        : seed_summary, card);
    speed_label->setObjectName("cardInfoLabel");
    speed_label->setMinimumWidth(64);
    speed_label->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    speed_label->setToolTip(!seed_summary.isEmpty() ? seed_column_tooltip(snap)
        : (active ? speed_display_text(snap) : speed_display_tooltip(snap)));
    info_layout->addWidget(speed_label);

    auto* status_label = new QLabel(record.status_text, card);
    status_label->setObjectName("cardStatusBadge");
    // Semantic status badge via the QSS taskStatus attribute selector
    // (UI-ELEVATION-001); cards are rebuilt on every grid sync, so the
    // creation-time property is sufficient. Stretch before the badge
    // pins it to the card's right edge.
    status_label->setProperty("taskStatus", semantic::status_key(snap.status));
    status_label->setAlignment(Qt::AlignCenter);
    info_layout->addStretch(1);
    info_layout->addWidget(status_label, 0, Qt::AlignRight);

    card_layout->addLayout(info_layout);

    // 操作按钮(图标化)
    auto* actions_layout = new QHBoxLayout();
    actions_layout->setSpacing(8);

    auto* pause_btn = new QToolButton(card);
    pause_btn->setObjectName("cardActionButton");
    pause_btn->setAutoRaise(true);
    pause_btn->setFixedSize(26, 26);
    pause_btn->setIconSize(QSize(14, 14));
    if (snap.status == falcon::TaskStatus::Downloading ||
        snap.status == falcon::TaskStatus::Preparing) {
        pause_btn->setIcon(icons::themed(icons::Id::Pause, icons::ColorRole::TextSecondary));
        pause_btn->setToolTip(tr("暂停"));
        connect(pause_btn, &QToolButton::clicked, this,
                [this, id = snap.id]() { emit pause_requested(id); });
    } else if (snap.status == falcon::TaskStatus::Paused ||
               snap.status == falcon::TaskStatus::Failed) {
        pause_btn->setIcon(icons::themed(icons::Id::Play, icons::ColorRole::TextSecondary));
        pause_btn->setToolTip(tr("继续"));
        connect(pause_btn, &QToolButton::clicked, this,
                [this, id = snap.id]() { emit resume_requested(id); });
    } else {
        // 终态/排队中无暂停语义,隐藏而非禁用占位
        pause_btn->setVisible(false);
    }
    actions_layout->addWidget(pause_btn);

    auto* delete_btn = new QToolButton(card);
    delete_btn->setObjectName("cardActionButton");
    delete_btn->setAutoRaise(true);
    delete_btn->setFixedSize(26, 26);
    delete_btn->setIconSize(QSize(14, 14));
    delete_btn->setIcon(icons::themed(icons::Id::Trash, icons::ColorRole::TextSecondary));
    delete_btn->setToolTip(tr("删除"));
    connect(delete_btn, &QToolButton::clicked, this, [this, id = snap.id]() {
        emit remove_task_requested(id);
    });
    actions_layout->addWidget(delete_btn);

    actions_layout->addStretch();
    card_layout->addLayout(actions_layout);

    // B18: 双击卡片 = 已完成任务的「打开文件」语义（事件过滤器捕获；
    // taskId 属性由 sync_task_grid 在装卡时打上，事件时读取）
    card->installEventFilter(this);

    // UI-DL-012: 卡片可聚焦（点击即聚焦，QSS #taskCard:focus 出环），
    // 聚焦时事件过滤器跟踪 grid_current_id_，卡片视图快捷键据此定位
    card->setFocusPolicy(Qt::ClickFocus);

    return card;
}

} // namespace falcon::desktop
