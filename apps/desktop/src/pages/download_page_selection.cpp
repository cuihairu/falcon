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

} // namespace falcon::desktop
