/**
 * @file download_page_grid.cpp
 * @brief Download Page Implementation (Xunlei-style)
 * @author Falcon Team
 * @date 2026-04-15
 */

#include "download_page.hpp"
#include "widgets/ui_components.hpp"
#include "dialogs/link_favorites_dialog.hpp"
#include "dialogs/connection_detail_dialog.hpp"
#include "services/extraction_service.hpp"
#include "services/task_order.hpp"
#include "services/task_visibility.hpp"
#include "services/download_queue_policy.hpp"
#include "utils/icon_utils.hpp"
#include "utils/elevation.hpp"
#include "utils/status_style.hpp"
#include "widgets/task_table_widget.hpp"

#include <QButtonGroup>
#include <QCheckBox>
#include <QSignalBlocker>
#include <QResizeEvent>
#include <QHeaderView>
#include <QProgressBar>
#include <QStyle>
#include <QMenu>
#include <QAction>
#include <memory>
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
constexpr int kTaskCardMinWidth = 316;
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
    grid_layout_->setContentsMargins(3, 3, 3, 4);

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
    const QSignalBlocker blocker(filter_edit_);
    filter_edit_->setText(text);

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

    std::unique_ptr<QMenu> menu(build_grid_context_menu(record->snapshot, record->save_path));

    menu->exec(grid_widget_->mapToGlobal(pos));
}

QMenu* DownloadPage::build_grid_context_menu(const falcon::daemon::rpc::TaskSnapshot& snapshot,
                                             const QString& save_path)
{
    auto* menu_ptr = new QMenu(this);
    QMenu& menu = *menu_ptr;

    // 根据任务状态显示不同菜单项
    const auto status = snapshot.status;

    // 暂停/继续（菜单项与 Ctrl+P 快捷键共用 pause_or_resume_task，todo UI-DL-012；
    // 「暂停下载」与表格菜单同款逐字对齐 ui-next task-context-menu）
    if (status == falcon::TaskStatus::Downloading ||
        status == falcon::TaskStatus::Preparing) {
        auto* pause_action = menu.addAction(tr("暂停下载"));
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
    const QString save_path_for_open = save_path;
    if (snapshot.status == falcon::TaskStatus::Completed) {
        // 菜单项与 Return 快捷键共用 open_task_file（todo UI-DL-012）
        auto* open_file_action = menu.addAction(tr("打开文件"));
        open_file_action->setShortcut(QKeySequence(QStringLiteral("Return")));
        connect(open_file_action, &QAction::triggered, this,
                [this, save_path_for_open]() {
                    open_task_file(save_path_for_open);
                });

        // UIP-069: the grid's completed menu was missing the table's
        // redownload entry; reuse the same action so both menus match.
        const QString redownload_dir =
            QFileInfo(save_path_for_open.isEmpty()
                          ? QString::fromStdString(snapshot.url)
                          : save_path_for_open).absolutePath();
        create_redownload_action(menu, QString::fromStdString(snapshot.url),
                                 redownload_dir);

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

    const QString url_for_copy = QString::fromStdString(snapshot.url);
    const bool completed_card = view_mode_ == DownloadViewMode::Completed;
    const auto add_copy_action = [&menu, this, url_for_copy]() {
        auto* action = menu.addAction(tr("复制下载链接"));
        action->setShortcut(QKeySequence(QStringLiteral("Ctrl+C")));
        // 菜单项与 Ctrl+C 快捷键共用 copy_task_url（todo UI-DL-012）
        connect(action, &QAction::triggered, this,
                [this, url_for_copy]() { copy_task_url(url_for_copy); });
    };
    // 差异 42：已完成卡片按原型顺序 彻底删除 → 移动文件到 → 复制下载链接
    if (!completed_card) {
        add_copy_action();
    }

    // ui-next 屏3/25（网格视图）：文件详情 / 收藏 / 添加到云盘 / 移动文件到 / 彻底删除
    const falcon::daemon::rpc::TaskSnapshot snapshot_for_menu = snapshot;
    const auto menu_task_id_for_detail = snapshot.id;

    auto* detail_action = menu.addAction(tr("文件详情"));
    detail_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+I")));
    connect(detail_action, &QAction::triggered, this, [this, snapshot_for_menu]() {
        emit file_details_requested(snapshot_for_menu);
    });

    auto* favorite_action = menu.addAction(tr("收藏至我的收藏"));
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

    // 移动文件到（todo UI-DL-009；UI-RD-002 差异 43 标签化，与表格菜单共用）
    if (completed_card) {
        auto* completed_purge = menu.addAction(tr("彻底删除"));
        completed_purge->setShortcut(QKeySequence(QStringLiteral("Shift+Del")));
        connect(completed_purge, &QAction::triggered, this,
                [this, menu_task_id_for_detail]() {
                    confirm_task_purge({menu_task_id_for_detail});
                });
    }

    append_move_menu(menu, static_cast<falcon::TaskId>(menu_task_id_for_detail),
                     save_path);

    if (completed_card) {
        add_copy_action();
    } else {
        auto* purge_action = menu.addAction(tr("彻底删除"));
        purge_action->setEnabled(view_mode_ == DownloadViewMode::Completed);
        purge_action->setShortcut(QKeySequence(QStringLiteral("Shift+Del")));
        connect(purge_action, &QAction::triggered, this,
                [this, menu_task_id_for_detail]() {
                    confirm_task_purge({menu_task_id_for_detail});
                });
    }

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

    // 删除（与表格菜单同款，逐字对齐 ui-next 两屏菜单）
    auto* delete_action = menu.addAction(tr("删除"));
    delete_action->setShortcut(QKeySequence(QStringLiteral("Del")));
    connect(delete_action, &QAction::triggered, this, [this, id = snapshot.id]() {
        context_remove_to_trash(static_cast<qulonglong>(id));
    });

    decorate_context_menu(menu_ptr);
    return menu_ptr;
}

void DownloadPage::sync_task_grid()
{
    // Keep the widgets for live tasks. Refreshing the speed must not destroy a
    // button between mouse-down and mouse-up, reset focus, or close a popup.
    QHash<QString, QWidget*> transfers;
    QHash<qulonglong, QWidget*> existing;
    QList<QWidget*> previous;
    for (int i = 0; i < grid_layout_->count(); ++i) {
        auto* card = grid_layout_->itemAt(i)->widget();
        if (card->property("transferId").isValid()) transfers.insert(card->property("transferId").toString(), card);
        else existing.insert(card->property("taskId").toULongLong(), card);
        previous.append(card);
    }
    QList<QWidget*> ordered;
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

        auto* card = existing.take(id);
        if (!card) card = create_task_card(record);
        update_task_card(card, record);
        ordered.append(card);
    }
    for (const auto& transfer : device_transfers_) {
        if (!transfer_id_by_row_.values().contains(transfer.id)) continue;
        auto* card = transfers.take(transfer.id);
        if (!card) {
            card = new QWidget(grid_widget_);
            card->setObjectName("taskCard");
            card->setProperty("transferId", transfer.id);
            card->setFixedHeight(138);
            auto* body = new QVBoxLayout(card);
            body->setContentsMargins(15, 12, 15, 12);
            auto* heading = new QHBoxLayout;
            heading->addWidget(ui::file_mark(QFileInfo(transfer.name).suffix(), card));
            auto* title = new ui::ElidedLabel(transfer.name, card);
            title->setObjectName("workspaceStrong");
            heading->addWidget(title, 1);
            auto* cancel = ui::button(tr("取消"), card, "quietAction");
            heading->addWidget(cancel);
            connect(cancel, &QPushButton::clicked, this, [this, id = transfer.id] {
                emit cancel_device_transfer_requested(id);
            });
            body->addLayout(heading);
            body->addWidget(new ui::ProgressBar(card));
            body->addWidget(ui::label({}, card, "workspaceMeta"));
        }
        const int percent = transfer.size ? qBound(0, int(100.0 * transfer.transferred / transfer.size), 100) : 0;
        card->findChild<QProgressBar*>()->setValue(percent);
        card->findChild<QLabel*>("workspaceMeta")->setText(tr("设备间传输 · %1 · %2%").arg(transfer_status_text(transfer)).arg(percent));
        ordered.append(card);
    }
    for (auto* stale : transfers) { stale->hide(); stale->deleteLater(); }
    if (previous == ordered) return;
    while (auto* item = grid_layout_->takeAt(0)) delete item;
    for (auto* card : existing) {
        card->hide();
        card->deleteLater();
    }
    grid_columns_ = 0;
    for (auto* card : ordered) grid_layout_->addWidget(card, grid_layout_->count(), 0);
    reflow_task_grid();
}

void DownloadPage::reflow_task_grid()
{
    const auto margins = grid_layout_->contentsMargins();
    const int width = grid_scroll_area_->viewport()->width() - margins.left() - margins.right();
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
    const auto id = record.snapshot.id;
    auto* card = new QWidget(grid_widget_);
    card->setObjectName("taskCard");
    card->setProperty("taskId", QVariant::fromValue<qulonglong>(id));
    card->setMinimumHeight(138);
    card->setFocusPolicy(Qt::StrongFocus);
    card->installEventFilter(this);
    elevation::apply(card, elevation::Level::Card);

    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(15, 13, 15, 13);
    layout->setSpacing(8);
    auto* file = new QHBoxLayout;
    file->setSpacing(9);
    auto* check = new QCheckBox(card);
    connect(check, &QCheckBox::toggled, this, [this, card, id](bool checked) {
        set_task_checked(id, checked);
        card->setProperty("picked", checked);
        card->style()->unpolish(card);
        card->style()->polish(card);
        card->update();
    });
    file->addWidget(check);
    auto* ext = new QLabel(card);
    ext->setTextFormat(Qt::PlainText);
    ext->setObjectName("cardExtension");
    ext->setAlignment(Qt::AlignCenter);
    ext->setFixedHeight(30);
    ext->setMinimumWidth(30);
    file->addWidget(ext);
    auto* name = new ui::ElidedLabel(record.filename, card);
    name->setObjectName("cardFileName");
    file->addWidget(name, 1);
    layout->addLayout(file);

    auto* info = new QHBoxLayout;
    info->setSpacing(8);
    auto* percent = new QLabel(card);
    percent->setObjectName("cardPercent");
    info->addWidget(percent);
    auto* size = new ui::ElidedLabel({}, card);
    size->setObjectName("cardVolume");
    info->addWidget(size, 1);
    auto* speed = new QLabel(card);
    speed->setObjectName("cardSpeed");
    info->addWidget(speed);
    layout->addLayout(info);
    // ui-next card meta row: connection summary + clickable mirror / peer / DHT chips.
    auto* conn = new QWidget(card);
    conn->setObjectName("cardConn");
    auto* conn_layout = new QHBoxLayout(conn);
    conn_layout->setContentsMargins(0, 0, 0, 0);
    conn_layout->setSpacing(6);
    auto* conn_summary = new QLabel(conn);
    conn_summary->setObjectName("cardConnSummary");
    conn_summary->setTextFormat(Qt::PlainText);
    conn_layout->addWidget(conn_summary, 1);
    auto* conn_chips = new QWidget(conn);
    conn_chips->setObjectName("cardConnChips");
    auto* chips_row = new QHBoxLayout(conn_chips);
    chips_row->setContentsMargins(0, 0, 0, 0);
    chips_row->setSpacing(4);
    conn_layout->addWidget(conn_chips);
    layout->addWidget(conn);
    auto* progress = new ui::ProgressBar(card);
    progress->setObjectName("cardProgressBar");
    layout->addWidget(progress);

    auto* actions = new QHBoxLayout;
    actions->setSpacing(6);
    auto* status = new QLabel(card);
    status->setTextFormat(Qt::PlainText);
    status->setObjectName("cardStatusBadge");
    status->setAlignment(Qt::AlignCenter);
    status->setFixedHeight(21);
    actions->addWidget(status);
    actions->addStretch();
    actions->addWidget(task_actions(record, card));
    layout->addLayout(actions);
    return card;
}

void DownloadPage::update_task_card(QWidget* card, const TaskRecord& record)
{
    const auto& snap = record.snapshot;
    auto* check = card->findChild<QCheckBox*>();
    check->setAccessibleName(tr("选择 %1").arg(record.filename));
    check->setChecked(checked_tasks_.contains(snap.id));
    const auto suffix = QFileInfo(record.filename).suffix().left(4).toUpper();
    card->findChild<QLabel*>("cardExtension")->setText(suffix.isEmpty() ? tr("文件") : suffix);
    auto* name = static_cast<ui::ElidedLabel*>(card->findChild<QLabel*>("cardFileName"));
    name->set_value(record.filename);
    // 卡片与列表共用同一失败说明口径；详细错误贴近文件名，不只在状态角标里。
    name->setToolTip(filename_tooltip_text(record));
    static_cast<ui::ElidedLabel*>(card->findChild<QLabel*>("cardVolume"))->set_value(volume_text(record));

    auto* progress = static_cast<ui::ProgressBar*>(card->findChild<QProgressBar*>());
    progress->set_status(snap.status);
    progress->setValue(qBound(0, qRound(snap.progress * 100.0), 100));
    card->findChild<QLabel*>("cardPercent")->setText(QString::number(progress->value()) + "%");
    const bool active = snap.status == falcon::TaskStatus::Downloading ||
                        snap.status == falcon::TaskStatus::Preparing;
    auto* speed = card->findChild<QLabel*>("cardSpeed");
    speed->setText(active ? format_speed(snap.speed) : speed_display_text(snap));
    speed->setToolTip(speed_display_text(snap));
    if (auto* conn = card->findChild<QWidget*>("cardConn")) {
        const QString conn_text = active ? conn_info_text(snap) : QString();
        const ConnectionDetail detail = connection_detail_from_snapshot(snap, active);
        const bool has_chips = active && (detail.mirror_count + detail.peer_count +
                                          detail.dht_count) > 0;
        auto* summary = conn->findChild<QLabel*>("cardConnSummary");
        if (summary) summary->setText(conn_text);
        conn->setToolTip(conn_text);
        auto* chips_host = conn->findChild<QWidget*>("cardConnChips");
        if (chips_host) {
            ui::clear_layout(chips_host->layout());
            if (has_chips) {
                const QString task_name = QString::fromStdString(snap.output_path);
                auto* chips = make_connection_chips(
                    detail, chips_host,
                    [parent = card, task_name, detail](ConnectionDetailDialog::Kind kind) {
                        open_connection_detail(kind, task_name, detail, parent);
                    });
                chips_host->layout()->addWidget(chips);
            }
        }
        conn->setVisible(!conn_text.isEmpty() || has_chips);
    }

    auto* status = card->findChild<QLabel*>("cardStatusBadge");
    const auto remaining = active ? remaining_time_text(snap) : QString();
    const auto role = remaining.isEmpty() ? semantic::status_key(snap.status) : QStringLiteral("eta");
    if (status->property("taskStatus").toString() != role) {
        status->setProperty("taskStatus", role);
        status->style()->unpolish(status);
        status->style()->polish(status);
    }
    const std::string failure = queue_policy::failure_summary(
        record.error_text.toStdString(),
        snap.downloaded_bytes > 0u && snap.total_bytes > snap.downloaded_bytes);
    status->setText(remaining.isEmpty()
                        ? (failure.empty() ? status_text(record)
                                           : QString::fromStdString(failure))
                        : remaining);
    status->setToolTip(failure.empty() ? record.error_text
                                       : QString::fromStdString(failure));
    if (auto* button = card->findChild<QPushButton*>("taskToggle")) {
        button->setVisible(active || snap.status == falcon::TaskStatus::Paused ||
                           snap.status == falcon::TaskStatus::Failed);
        button->setText(active ? tr("暂停") : snap.status == falcon::TaskStatus::Failed
                                             ? tr("重试") : tr("继续"));
    }
}

} // namespace falcon::desktop
