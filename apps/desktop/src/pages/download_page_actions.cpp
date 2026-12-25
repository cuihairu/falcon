#include <utility>
/**
 * @file download_page_actions.cpp
 * @brief Download Page Implementation (Xunlei-style)
 * @author Falcon Team
 * @date 2026-04-15
 */

#include "download_page.hpp"
#include "dialogs/link_favorites_dialog.hpp"
#include "services/extraction_service.hpp"
#include "services/task_order.hpp"
#include "services/task_visibility.hpp"
#include "utils/format_utils.hpp"
#include "utils/icon_utils.hpp"
#include "widgets/task_table_widget.hpp"

#include <QButtonGroup>
#include <QDateTime>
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
#include <QFileDialog>
#include <QFileInfo>
#include <QFile>
#include <QDir>
#include <QFileDialog>
#include <QInputDialog>
#include <QLineEdit>
#include <QUrl>
#include <QSet>
#include <QStringList>
#include <QSettings>
#include <QMessageBox>
#include <QPushButton>
#include <QToolButton>
#include <algorithm>
#include <limits>

namespace falcon::desktop {

namespace {
constexpr int kRowHeight = 56;
constexpr int kSummaryCardWidth = 168;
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

} // namespace

void DownloadPage::on_new_task_clicked()
{
    if (view_mode_ == DownloadViewMode::Completed) {
        on_more_options_clicked();
        return;
    }
    emit new_task_requested();
}

void DownloadPage::on_more_options_clicked()
{
    QMenu menu(this);

    // 选中类条目统一按值捕获（菜单 exec 期间快照表可能被 update_tasks
    // 整体重建，指针不可跨 exec 存活）；网格视图无选中模型，无选中时
    // 这些条目禁用（诚实呈现，而非点了没反应）
    const TaskRecord* selected = selected_record();
    const qulonglong selected_id = selected ? selected->snapshot.id : 0;
    const QString selected_url =
        selected ? QString::fromStdString(selected->snapshot.url) : QString();
    const QString selected_dir = selected
        ? QFileInfo(selected->save_path.isEmpty()
                        ? QString::fromStdString(selected->snapshot.url)
                        : selected->save_path).absolutePath()
        : QString();

    if (view_mode_ == DownloadViewMode::Completed) {
        // ---- 已完成：清空完成记录 / 删除选中 / 重新下载 / 打开所在文件夹 ----
        auto* clear_finished_action = menu.addAction(tr("清空完成记录"));
        connect(clear_finished_action, &QAction::triggered, this, [this]() {
            emit remove_finished_tasks_requested();
        });

        auto* delete_selected_action = menu.addAction(tr("删除选中"));
        delete_selected_action->setEnabled(selected_id != 0);
        connect(delete_selected_action, &QAction::triggered, this,
                [this]() { confirm_remove_to_trash(selected_task_ids()); });

        // UI-DL-007：全选（已完成表格视图支持多选；网格卡片无选中模型置灰）
        auto* select_all_action = menu.addAction(tr("全选"));
        select_all_action->setEnabled(display_style_ == TaskDisplayStyle::Table);
        connect(select_all_action, &QAction::triggered, this,
                [this]() { select_all_completed_tasks(); });

        menu.addSeparator();

        auto* redownload_action =
            create_redownload_action(menu, selected_url, selected_dir);
        redownload_action->setEnabled(selected_id != 0 && !selected_url.isEmpty());

        auto* open_dir_action = menu.addAction(tr("打开所在文件夹"));
        open_dir_action->setEnabled(selected_id != 0 && !selected_dir.isEmpty());
        connect(open_dir_action, &QAction::triggered, this, [selected_dir]() {
            QDesktopServices::openUrl(QUrl::fromLocalFile(selected_dir));
        });
    } else {
        const auto apply = [this](Batch operation, bool active_only) {
            QList<falcon::TaskId> ids;
            for (const auto& record : std::as_const(task_records_)) {
                const auto& task = record.snapshot;
                if (!should_show(task)) continue;
                const bool running = task.status == falcon::TaskStatus::Downloading ||
                                     task.status == falcon::TaskStatus::Preparing;
                const bool waiting = task.status == falcon::TaskStatus::Paused ||
                                     task.status == falcon::TaskStatus::Pending;
                if ((operation == Batch::Pause && running) ||
                    (operation == Batch::Resume && (waiting || task.status == falcon::TaskStatus::Failed)) ||
                    (operation == Batch::Remove && (!active_only || running || waiting))) ids.append(task.id);
            }
            if (ids.isEmpty()) return;
            if (operation == Batch::Remove && QMessageBox::question(this, tr("移到回收站"),
                    tr("将当前筛选中的 %1 个任务移到回收站？").arg(ids.size())) != QMessageBox::Yes) return;
            for (auto id : ids) {
                if (operation == Batch::Pause) emit pause_requested(id);
                else if (operation == Batch::Resume) emit resume_requested(id);
                else emit remove_task_requested(id);
            }
        };
        menu.addAction(tr("全部开始"), this, [apply] { apply(Batch::Resume, false); });
        menu.addAction(tr("全部暂停"), this, [apply] { apply(Batch::Pause, false); });
        menu.addSeparator();
        menu.addAction(tr("全部取消"), this, [apply] { apply(Batch::Remove, true); });
        menu.addAction(tr("清空列表"), this, [apply] { apply(Batch::Remove, false); });
    }

    // 链接收藏库（todo UI-DL-010）：浏览/移除/再次打开收藏的链接，
    // 重启保持；再次下载经页面既有 redownload_requested 信号出站
    menu.addSeparator();
    auto* favorites_action = menu.addAction(tr("链接收藏库…"));
    connect(favorites_action, &QAction::triggered, this, [this]() {
        LinkFavoritesDialog dialog(this);
        connect(&dialog, &LinkFavoritesDialog::redownload_requested,
                this, &DownloadPage::redownload_requested);
        dialog.exec();
    });

    menu.exec(more_button_->mapToGlobal(more_button_->rect().bottomLeft()));
}

void DownloadPage::add_link_favorite(const QString& url)
{
    LinkFavoritesDialog::add_favorite(url);
}

void DownloadPage::on_pause_selected()
{
    const auto* record = record_from_sender();
    if (!record) {
        record = selected_record();
    }
    if (!record) {
        return;
    }

    const auto status = record->snapshot.status;
    if (status == falcon::TaskStatus::Downloading ||
        status == falcon::TaskStatus::Preparing) {
        emit pause_requested(record->snapshot.id);
    } else if (status == falcon::TaskStatus::Paused ||
               status == falcon::TaskStatus::Failed) {
        emit resume_requested(record->snapshot.id);
    }
}

void DownloadPage::on_resume_selected()
{
    if (const auto* record = selected_record()) {
        emit resume_requested(record->snapshot.id);
    }
}

void DownloadPage::on_delete_selected()
{
    const auto* record = record_from_sender();
    if (!record) {
        record = selected_record();
    }
    if (record) {
        emit remove_task_requested(record->snapshot.id);
    }
}

// 数量文案的唯一实现在 utils/format_utils.hpp（fmt::），表格列与
// 详情弹层共用一份；此壳只保住既有调用点签名
QString DownloadPage::format_bytes(uint64_t bytes)
{
    return fmt::bytes(bytes);
}

// 追加列内容：下载中=来源域名（从 URL host 派生，无 host 时显示协议），
// 已完成=保存位置目录（output_path 的真实父目录）。均为真实数据，非占位。
QString DownloadPage::extra_column_text(const falcon::daemon::rpc::TaskSnapshot& snapshot) const
{
    if (view_mode_ == DownloadViewMode::Completed) {
        if (!snapshot.output_path.empty()) {
            const QFileInfo info(QString::fromStdString(snapshot.output_path));
            const QString dir = info.absolutePath();
            return dir.isEmpty() ? QStringLiteral("—") : dir;
        }
        return QStringLiteral("—");
    }
    const QString url = QString::fromStdString(snapshot.url);
    const QString host = QUrl(url).host();
    if (!host.isEmpty()) {
        return host;
    }
    const QString scheme = QUrl(url).scheme();
    return scheme.isEmpty() ? QStringLiteral("—") : scheme;
}

QString DownloadPage::format_speed(uint64_t bytes_per_second)
{
    return fmt::speed(bytes_per_second);
}

QString DownloadPage::format_duration(uint64_t seconds)
{
    return fmt::duration(seconds);
}

QString DownloadPage::remaining_time_text(
    const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    return fmt::remaining_time(snapshot);
}

// 完成时刻列文本(epoch 秒 → 本地时间短格式)。旧记录无 completedAt 字段
// 返回空串——空单元格即「旧记录显示空值」验收项。
QString DownloadPage::completed_time_text(
    const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    if (!snapshot.completed_at) {
        return QString();
    }
    return QDateTime::fromSecsSinceEpoch(
                       static_cast<qint64>(*snapshot.completed_at))
        .toString(QStringLiteral("MM-dd HH:mm"));
}

QString DownloadPage::speed_display_tooltip(
    const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    if (snapshot.status != falcon::TaskStatus::Completed || !snapshot.completed_at) {
        return QString();
    }
    return QDateTime::fromSecsSinceEpoch(
                       static_cast<qint64>(*snapshot.completed_at))
        .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

QString DownloadPage::speed_display_text(
    const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    if (snapshot.status == falcon::TaskStatus::Completed) {
        return completed_time_text(snapshot);
    }
    const bool active = snapshot.status == falcon::TaskStatus::Downloading ||
                        snapshot.status == falcon::TaskStatus::Preparing;
    if (!active) {
        return QStringLiteral("—");
    }
    QString text = format_speed(snapshot.speed);
    if (const QString remaining = remaining_time_text(snapshot); !remaining.isEmpty()) {
        text += QStringLiteral(" · ") + remaining;
    }
    return text;
}

QString DownloadPage::seeding_text(
    const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    // 列文本保持简短(做种中/已停止),停止原因(达标/手动)由 seed_stop_reason
    // 经 tooltip/托盘通知区分
    if (snapshot.seeding_active) {
        return QObject::tr("做种中");
    }
    if (snapshot.seed_uploaded_bytes > 0) {
        return QObject::tr("已停止");
    }
    return QString();
}

QString DownloadPage::seed_ratio_text(
    const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    const double ratio = snapshot.seed_ratio();
    if (ratio <= 0.0) {
        return QString();
    }
    return QString::number(ratio, 'f', 2);
}

QString DownloadPage::seed_duration_text(
    const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    if (snapshot.seeded_seconds < 60.0) {
        return QString();
    }
    const auto total_minutes = static_cast<long long>(snapshot.seeded_seconds / 60.0);
    if (total_minutes >= 60) {
        return QObject::tr("%1时%2分")
            .arg(total_minutes / 60)
            .arg(total_minutes % 60);
    }
    return QObject::tr("%1分").arg(total_minutes);
}

// 做种列汇总文本:"做种中 · 1.20 · 2时15分";无做种信息返回空串
QString DownloadPage::seed_column_text(
    const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    const QString status = seeding_text(snapshot);
    if (status.isEmpty()) {
        return snapshot.upload_active ? QObject::tr("P2P 上传中") : QString();
    }
    QString text = status;
    if (const QString ratio = seed_ratio_text(snapshot); !ratio.isEmpty()) {
        text += QStringLiteral(" · ") + ratio;
    }
    if (const QString duration = seed_duration_text(snapshot); !duration.isEmpty()) {
        text += QStringLiteral(" · ") + duration;
    }
    return text;
}

// 节点列文本:"种子 3 · 连接 10";协议层未上报(单源协议/旧 daemon)
// 返回空串(空值)。0 是真实计数照常展示(todo UI-DL-004)
QString DownloadPage::node_column_text(
    const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    QStringList parts;
    if (snapshot.num_seeders.has_value()) {
        parts << tr("种子 %1").arg(*snapshot.num_seeders);
    }
    if (snapshot.num_connections.has_value()) {
        parts << tr("连接 %1").arg(*snapshot.num_connections);
    }
    return parts.join(QLatin1String(" · "));
}

// 做种 tooltip:上传/下载量明细(表格列宽装不下,收进悬浮提示)
QString DownloadPage::seed_column_tooltip(
    const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    QStringList lines;
    const QString summary = seed_column_text(snapshot);
    if (!summary.isEmpty()) {
        lines << summary;
    }
    lines << tr("上传 %1 / 下载 %2")
                 .arg(format_bytes(snapshot.seed_uploaded_bytes),
                      format_bytes(snapshot.seed_downloaded_bytes));
    if (!snapshot.seeding_active) {
        const QString reason =
            QString::fromStdString(snapshot.seed_stop_reason);
        if (reason == QLatin1String("manual")) {
            lines << tr("做种已手动停止");
        } else if (reason == QLatin1String("limit_reached")) {
            lines << tr("做种已达份额/时长上限，自动停止");
        } else {
            lines << tr("做种已结束(达标或手动停止)");
        }
    }
    return lines.join(QLatin1Char('\n'));
}

void DownloadPage::show_context_menu(const QPoint& pos)
{
    const auto* item = task_table_->itemAt(pos);
    if (!item) {
        return;
    }

    // 设备间传输行（todo UI-D2D-001）：合成行无任务 id，走传输分支
    if (transfer_id_by_row_.contains(item->row())) {
        auto* transfer_menu = build_transfer_context_menu(item->row());
        transfer_menu->exec(task_table_->mapToGlobal(pos));
        delete transfer_menu;  // 建时即挂 this，exec 完毕即收
        return;
    }

    auto* menu = build_task_context_menu(item->row());
    if (!menu) {
        return;
    }
    menu->exec(task_table_->mapToGlobal(pos));
    delete menu;  // 建时即挂 this，exec 完毕即收（同传输菜单惯例）
}

void DownloadPage::decorate_context_menu(QMenu* menu)
{
    if (!menu) return;
    // Prototype task-context-menu: every row carries a 14px themed glyph, and
    // destructive rows use the danger text colour.
    static const QMap<QString, icons::Id> icons_by_text{
        {QStringLiteral("暂停下载"), icons::Id::Pause},
        {QStringLiteral("继续"), icons::Id::Play},
        {QStringLiteral("停止做种"), icons::Id::Square},
        {QStringLiteral("打开文件"), icons::Id::File},
        {QStringLiteral("重新下载"), icons::Id::Refresh},
        {QStringLiteral("重命名"), icons::Id::File},
        {QStringLiteral("打开所在文件夹"), icons::Id::FolderOpen},
        {QStringLiteral("复制链接"), icons::Id::Link},
        {QStringLiteral("移动到…"), icons::Id::Folder},
        {QStringLiteral("解压到…"), icons::Id::FolderOpen},
        {QStringLiteral("发送到设备"), icons::Id::Devices},
        {QStringLiteral("全选"), icons::Id::CheckCircle},
        {QStringLiteral("取消全选"), icons::Id::X},
        {QStringLiteral("详情"), icons::Id::Search},
    };
    for (auto* action : menu->actions()) {
        if (action->isSeparator()) continue;
        if (action->icon().isNull()) {
            const auto it = icons_by_text.constFind(action->text());
            const icons::Id id = it != icons_by_text.cend()
                ? *it
                : (action->menu() ? icons::Id::ArrowDown : icons::Id::MoreHorizontal);
            action->setIcon(icons::themed(id, icons::ColorRole::TextSecondary).pixmap(14, 14));
        }
        if (action->text().contains(QStringLiteral("删除")))
            action->setProperty("danger", true);
    }
}

QAction* DownloadPage::create_redownload_action(QMenu& menu, const QString& url,
                                              const QString& output_dir)
{
    auto* action = menu.addAction(tr("重新下载"));
    action->setEnabled(!url.isEmpty());
    connect(action, &QAction::triggered, this, [this, url, output_dir]() {
        // UI-DL-008：沿用原链接与保存目录
        emit redownload_requested(url, output_dir);
    });
    return action;
}

QMenu* DownloadPage::build_task_context_menu(int row)
{
    const auto* record = record_at_row(row);
    if (!record) {
        return nullptr;
    }

    auto* menu = new QMenu(this);

    // UI-DL-007：已完成表格视图多选（右键命中选中行之一）→ 批量菜单。
    // 单文件类动作（打开/重命名/重新下载/移动到等）在多选下语义有歧义，
    // 只保留批量删除（进回收站）/彻底删除（一次确认）/全选
    const auto batch_ids = selected_task_ids();
    if (view_mode_ == DownloadViewMode::Completed &&
        display_style_ == TaskDisplayStyle::Table &&
        batch_ids.size() > 1 &&
        batch_ids.contains(static_cast<falcon::TaskId>(record->snapshot.id))) {
        auto* select_all_action = menu->addAction(tr("全选"));
        connect(select_all_action, &QAction::triggered, this,
                [this]() { select_all_completed_tasks(); });
        // ui-next completed-context-menu 多选态契约：菜单带「取消全选」
        auto* clear_select_action = menu->addAction(tr("取消全选"));
        connect(clear_select_action, &QAction::triggered, this, [this]() {
            task_table_->selectionModel()->clearSelection();
        });
        menu->addSeparator();
        auto* delete_action = menu->addAction(
            tr("删除选中（%1 项）").arg(batch_ids.size()));
        connect(delete_action, &QAction::triggered, this,
                [this]() { confirm_remove_to_trash(selected_task_ids()); });
        auto* purge_action = menu->addAction(
            tr("彻底删除选中（%1 项）").arg(batch_ids.size()));
        connect(purge_action, &QAction::triggered, this,
                [this]() { purge_selected_tasks(); });
        decorate_context_menu(menu);
        return menu;
    }

    // 根据任务状态显示不同菜单项
    const auto status = record->snapshot.status;

    // 暂停/继续（菜单项与 Ctrl+P 快捷键共用 pause_or_resume_task，todo UI-DL-012；
    // 「暂停下载」逐字对齐 ui-next task-context-menu）
    if (status == falcon::TaskStatus::Downloading ||
        status == falcon::TaskStatus::Preparing) {
        auto* pause_action = menu->addAction(tr("暂停下载"));
        pause_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+P")));
        connect(pause_action, &QAction::triggered, this,
                [this, id = record->snapshot.id, status]() {
                    pause_or_resume_task(id, status);
                });
    } else if (status == falcon::TaskStatus::Paused ||
               status == falcon::TaskStatus::Failed) {
        auto* resume_action = menu->addAction(tr("继续"));
        resume_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+P")));
        connect(resume_action, &QAction::triggered, this,
                [this, id = record->snapshot.id, status]() {
                    pause_or_resume_task(id, status);
                });
    }

    // 停止做种(做种中的 BitTorrent 任务;终态停止,任务保持已完成)
    if (record->snapshot.seeding_active) {
        auto* stop_seed_action = menu->addAction(tr("停止做种"));
        connect(stop_seed_action, &QAction::triggered, this,
                [this, id = record->snapshot.id]() { emit stop_seeding_requested(id); });
    }

    menu->addSeparator();

    // 打开文件/文件夹与复制链接按值捕获快照内容：菜单 exec 期间任务表可能被
    // update_tasks 整体重建，不能捕获指向 task_records_ 的指针
    const QString save_path_for_open = record->save_path;
    if (record->snapshot.status == falcon::TaskStatus::Completed) {
        // B18: 已完成任务右键补「打开文件」（系统默认程序；菜单项与
        // Return 快捷键共用 open_task_file，todo UI-DL-012）
        auto* open_file_action = menu->addAction(tr("打开文件"));
        open_file_action->setShortcut(QKeySequence(QStringLiteral("Return")));
        connect(open_file_action, &QAction::triggered, this,
                [this, save_path_for_open]() {
                    open_task_file(save_path_for_open);
                });

        // UI-RD-002 差异 42：原型已完成行菜单含「重新下载」——复用批量
        // 菜单同一装配（红下载信号 → MainWindow 沿用原目录 + 同名不覆盖）
        const QString redownload_dir =
            QFileInfo(save_path_for_open.isEmpty()
                          ? QString::fromStdString(record->snapshot.url)
                          : save_path_for_open).absolutePath();
        create_redownload_action(*menu, QString::fromStdString(record->snapshot.url),
                                 redownload_dir);

        // UI-DL-006: 重命名（仅文件名，磁盘与任务记录同步；打开入口随
        // 快照刷新自动指向新路径）
        const auto rename_task_id = record->snapshot.id;
        const QString current_name =
            QFileInfo(QString::fromStdString(record->snapshot.output_path))
                .fileName();
        auto* rename_action = menu->addAction(tr("重命名"));
        rename_action->setShortcut(QKeySequence(QStringLiteral("F2")));
        connect(rename_action, &QAction::triggered, this,
                [this, rename_task_id, current_name]() {
                    request_task_rename(rename_task_id, current_name);
                });

        // F-DL-EXTRACT: 「解压到…」仅压缩包成品出项（libarchive 未接入整组隐藏）
        const QString output_for_extract =
            QString::fromStdString(record->snapshot.output_path);
        if (DownloadPage::archive_extractable(output_for_extract)) {
            auto* extract_action = menu->addAction(tr("解压到…"));
            connect(extract_action, &QAction::triggered, this,
                    [this, output_for_extract]() {
                        extract_completed_archive(output_for_extract);
                    });

            // 「自动解压」子菜单：每任务覆盖（总是/从不/跟随全局），
            // 完成时由 MainWindow 按覆盖 + 全局开关决定是否自动解压
            const auto extract_task_id = record->snapshot.id;
            const QString gid_for_menu =
                QString::number(static_cast<qulonglong>(extract_task_id));
            auto* auto_menu = menu->addMenu(tr("自动解压"));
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
    auto* open_dir_action = menu->addAction(tr("打开文件夹"));
    open_dir_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+E")));
    // 菜单项与 Ctrl+E 快捷键共用 open_task_folder（todo UI-DL-012）
    connect(open_dir_action, &QAction::triggered, this,
            [this, save_path_for_open]() {
                open_task_folder(save_path_for_open);
            });

    const QString url_for_copy = QString::fromStdString(record->snapshot.url);
    // 差异 42：已完成行菜单按原型顺序 彻底删除 → 移动文件到 → 复制下载链接；
    // 其它状态下「复制下载链接」保持原位（彻底删除也在原位）
    const bool completed_row = status == falcon::TaskStatus::Completed;
    QAction* copy_url_action = nullptr;
    if (!completed_row) {
        copy_url_action = menu->addAction(tr("复制下载链接"));
        copy_url_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+C")));
        // 菜单项与 Ctrl+C 快捷键共用 copy_task_url（todo UI-DL-012）
        connect(copy_url_action, &QAction::triggered, this,
                [this, url_for_copy]() { copy_task_url(url_for_copy); });
    }

    // ui-next 屏3/25：文件详情 / 收藏 / 添加到云盘 / 移动文件到 / 彻底删除。
    // 快照按值捕获——菜单 exec 期间 task_records_ 可能被轮询重建，不能捕获指针。
    const falcon::daemon::rpc::TaskSnapshot snapshot_for_menu = record->snapshot;
    const auto menu_task_id_for_detail = record->snapshot.id;
    // 差异 42：已完成行菜单按原型顺序 彻底删除 → 移动到 → 复制链接

    auto* detail_action = menu->addAction(tr("文件详情"));
    detail_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+I")));
    connect(detail_action, &QAction::triggered, this, [this, snapshot_for_menu]() {
        emit file_details_requested(snapshot_for_menu);
    });

    auto* favorite_action = menu->addAction(tr("收藏至我的收藏"));
    connect(favorite_action, &QAction::triggered, this, [this, snapshot_for_menu]() {
        toggle_favorite(QString::fromStdString(snapshot_for_menu.output_path));
    });

    // 链接收藏库（todo UI-DL-010）：收藏任务来源链接，跨重启保持
    auto* favorite_link_action = menu->addAction(tr("收藏此链接"));
    favorite_link_action->setEnabled(!snapshot_for_menu.url.empty());
    connect(favorite_link_action, &QAction::triggered, this,
            [snapshot_for_menu]() {
                LinkFavoritesDialog::add_favorite(
                    QString::fromStdString(snapshot_for_menu.url));
            });

    auto* add_cloud_action = menu->addAction(tr("添加到云盘"));
    add_cloud_action->setEnabled(status == falcon::TaskStatus::Completed);
    add_cloud_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+Y")));
    connect(add_cloud_action, &QAction::triggered, this,
            [this, save_path_for_open]() {
                emit add_to_cloud_requested(save_path_for_open);
            });

    // 发送到其他设备（todo UI-D2D-001）：daemon 模式才有配对台账与
    // 传输面（set_device_transfer_enabled 由 MainWindow 打开）
    append_send_to_device_action(*menu, save_path_for_open);

    // 差异 42：已完成行按原型先出「彻底删除」，再「移动文件到」，再「复制
    // 下载链接」（下载中行保持原位）
    if (completed_row) {
        auto* completed_purge = menu->addAction(tr("彻底删除"));
        completed_purge->setShortcut(QKeySequence(QStringLiteral("Shift+Del")));
        connect(completed_purge, &QAction::triggered, this,
                [this, menu_task_id_for_detail]() {
                    confirm_task_purge({menu_task_id_for_detail});
                });
    }

    // 移动文件到（todo UI-DL-009；UI-RD-002 差异 43 标签化）
    append_move_menu(*menu, record->snapshot.id, save_path_for_open);

    if (completed_row) {
        copy_url_action = menu->addAction(tr("复制下载链接"));
        copy_url_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+C")));
        connect(copy_url_action, &QAction::triggered, this,
                [this, url_for_copy]() { copy_task_url(url_for_copy); });
    } else {
        auto* purge_action = menu->addAction(tr("彻底删除"));
        // 非回收站任务：原型中「彻底删除」置灰（下载中视图）
        purge_action->setEnabled(view_mode_ == DownloadViewMode::Completed);
        purge_action->setShortcut(QKeySequence(QStringLiteral("Shift+Del")));
        connect(purge_action, &QAction::triggered, this,
                [this, menu_task_id_for_detail]() {
                    confirm_task_purge({menu_task_id_for_detail});
                });
    }

    menu->addSeparator();

    // 优先级子菜单
    auto* priority_menu = menu->addMenu(tr("优先级"));
    const auto current_priority = record->snapshot.priority;
    const auto task_id = record->snapshot.id;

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

    // 已完成单选菜单补「全选」（ui-next completed-context-menu 13 项含
    // 全选 Ctrl A；下载中视图单选语义，不提供）
    if (view_mode_ == DownloadViewMode::Completed) {
        menu->addSeparator();
        auto* select_all_action = menu->addAction(tr("全选"));
        select_all_action->setShortcut(QKeySequence(QStringLiteral("Ctrl+A")));
        connect(select_all_action, &QAction::triggered, this,
                [this]() { select_all_completed_tasks(); });
    }

    menu->addSeparator();

    // 删除（按值捕获：菜单 exec 期间行号可能被 update_tasks 重排；
    // 「删除」逐字对齐 ui-next 两屏菜单，与「彻底删除」相邻成对）
    const auto menu_task_id = record->snapshot.id;
    auto* delete_action = menu->addAction(tr("删除"));
    delete_action->setShortcut(QKeySequence(QStringLiteral("Del")));
    connect(delete_action, &QAction::triggered, this,
            [this, menu_task_id]() { context_remove_to_trash(static_cast<qulonglong>(menu_task_id)); });

    // 复用 UI-DL-007 批量分支的判定：已完成表格多选且当前行在选中集
    // 走批量菜单（含取消全选），故此处只对「多选但右键行未选中」补
    // 「取消全选」——多选真值下任一菜单都能一键清空（原型多选态契约）
    if (completed_row && display_style_ == TaskDisplayStyle::Table &&
        batch_ids.size() > 1 &&
        !batch_ids.contains(static_cast<falcon::TaskId>(menu_task_id))) {
        menu->addSeparator();
        auto* clear_select_action = menu->addAction(tr("取消全选"));
        connect(clear_select_action, &QAction::triggered, this, [this]() {
            task_table_->selectionModel()->clearSelection();
        });
    }

    decorate_context_menu(menu);
    return menu;
}

void DownloadPage::request_task_rename(falcon::TaskId id, const QString& current_name)
{
    bool accepted = false;
    const QString new_name = QInputDialog::getText(
        this, tr("重命名"), tr("新文件名"), QLineEdit::Normal, current_name, &accepted);
    if (accepted && !new_name.isEmpty() && new_name != current_name) {
        emit rename_task_requested(id, new_name);
    }
}

void DownloadPage::toggle_favorite(const QString& save_path)
{
    if (save_path.isEmpty()) {
        return;
    }
    QSettings settings;
    QStringList favorites = settings.value(QStringLiteral("favorites/paths")).toStringList();
    const QString key = QFileInfo(save_path).absoluteFilePath();
    if (favorites.contains(key)) {
        favorites.removeAll(key);
        QMessageBox::information(this, tr("收藏夹"), tr("已从收藏夹移除：%1").arg(key));
    } else {
        favorites.append(key);
        QMessageBox::information(this, tr("收藏夹"), tr("已加入收藏夹：%1").arg(key));
    }
    settings.setValue(QStringLiteral("favorites/paths"), favorites);
    settings.sync();
}

// ---- 解压（todo F-DL-EXTRACT，表格/卡片菜单共用实现） ----

bool DownloadPage::archive_extractable(const QString& output_path)
{
    return ExtractionService::available()
           && ExtractionService::is_archive_path(output_path);
}

void DownloadPage::extract_completed_archive(const QString& output_path)
{
    if (!archive_extractable(output_path)) {
        return;
    }
    QString dest_dir = QFileDialog::getExistingDirectory(
        this, tr("解压到"),
        ExtractionService::default_dest_for(output_path));
    if (dest_dir.isEmpty()) {
        return; // 用户取消：不动
    }
    emit extract_archive_requested(output_path, dest_dir);
}

/// 设备间传输行右键菜单（todo UI-D2D-001）：只一项「取消传输」，
/// 终态行置灰（daemon 侧同语义——终态无可取消的动作）
QMenu* DownloadPage::build_transfer_context_menu(int row)
{
    auto* menu = new QMenu(this);
    const QString transfer_id = transfer_id_by_row_.value(row);
    auto* cancel_action = menu->addAction(tr("取消传输"));
    for (const auto& row_data : device_transfers_) {
        if (row_data.id == transfer_id
            && (row_data.status != QStringLiteral("queued")
                && row_data.status != QStringLiteral("sending"))) {
            cancel_action->setEnabled(false);
        }
    }
    connect(cancel_action, &QAction::triggered, this,
            [this, transfer_id]() {
                emit cancel_device_transfer_requested(transfer_id);
            });
    decorate_context_menu(menu);
    return menu;
}

/// 「发送到其他设备」动作装配：daemon 模式开关门控（进程内引擎模式
/// 无对端，菜单里干脆不出现该项）
QAction* DownloadPage::append_send_to_device_action(QMenu& menu,
                                                    const QString& save_path)
{
    if (!device_transfer_enabled_) {
        return nullptr;
    }
    auto* send_action = menu.addAction(tr("发送到其他设备"));
    connect(send_action, &QAction::triggered, this,
            [this, save_path]() {
                emit send_to_device_requested(save_path);
            });
    return send_action;
}

void DownloadPage::set_custom_dir_picker(std::function<QString(QWidget*)> picker)
{
    custom_dir_picker_ = std::move(picker);
}

/// 「移动文件到」子菜单（UI-RD-002 差异 43）：标签 + 路径副行对齐原型
/// 「软件 /Downloads/Software」「系统镜像 /Downloads/ISO」；默认目录 = 当前
/// 所在目录，勾选且置灰（同目录移动 = 目标已存在）。自定义路径经注入的
/// 选择器取目标，取消不发信号。表格/卡片两种菜单共用此装配。
QMenu* DownloadPage::append_move_menu(QMenu& menu, falcon::TaskId id,
                                      const QString& save_path)
{
    auto* move_menu = menu.addMenu(tr("移动文件到"));
    const QString current_dir = QFileInfo(save_path).absolutePath();
    struct DirEntry {
        QString label;
        QString path;
    };
    const QList<DirEntry> entries = {
        {tr("默认目录"), current_dir},
        {tr("软件"), current_dir + QStringLiteral("/Software")},
        {tr("系统镜像"), current_dir + QStringLiteral("/ISO")},
    };
    for (const DirEntry& entry : entries) {
        auto* action = move_menu->addAction(
            QStringLiteral("%1  %2").arg(entry.label, entry.path));
        action->setToolTip(entry.path);
        if (entry.path == current_dir) {
            action->setCheckable(true);
            action->setChecked(true);
            action->setEnabled(false);
            continue;
        }
        const QString target = entry.path;
        connect(action, &QAction::triggered, this, [this, id, target]() {
            emit move_task_requested(id, target);
        });
    }
    move_menu->addSeparator();
    auto* custom_action = move_menu->addAction(tr("自定义路径…"));
    connect(custom_action, &QAction::triggered, this, [this, id, current_dir]() {
        const QString target = custom_dir_picker_
            ? custom_dir_picker_(this)
            : QFileDialog::getExistingDirectory(
                  this, tr("移动文件到"), current_dir);
        if (target.isEmpty()) {
            return; // 用户取消：不动
        }
        emit move_task_requested(id, target);
    });
    return move_menu;
}

} // namespace falcon::desktop
