#include "dialog_footer.hpp"
#include "flow_dialogs.hpp"

#include "file_preview.hpp"
#include "dialogs/connection_detail_dialog.hpp"
#include "services/account_client.hpp"
#include "services/download_dialog_policy.hpp"
#include "services/extraction_service.hpp"
#include "services/local_store.hpp"
#include "services/nearby_browser.hpp"
#include "widgets/proto_widgets.hpp"
#include "widgets/ui_components.hpp"
#include "utils/format_utils.hpp"
#include "utils/icon_utils.hpp"
#include "utils/qr_code.hpp"
#include "utils/status_style.hpp"

#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QKeyEvent>
#include <QPainterPath>
#include <QRubberBand>
#include <QScreen>
#include <QPushButton>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QTimer>
#include <QClipboard>
#include <QComboBox>
#include <QApplication>
#include <QFrame>
#include <QFont>
#include <QFileInfo>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QList>
#include <QListWidget>
#include <QProgressBar>
#include <QRandomGenerator>
#include <QMessageBox>
#include <QtConcurrent>

namespace falcon::desktop::proto {
namespace {

/** 解压错误 → 用户文案（todo F-DL-EXTRACT，弹层失败提示共用） */
QString archive_error_text(falcon::desktop::ArchiveError error)
{
    switch (error) {
    case falcon::desktop::ArchiveError::None:
        return {};
    case falcon::desktop::ArchiveError::LibarchiveMissing:
        return QObject::tr("解压库未接入");
    case falcon::desktop::ArchiveError::CannotOpen:
        return QObject::tr("打不开该压缩包（格式不支持或已损坏）");
    case falcon::desktop::ArchiveError::NotRegularFile:
        return QObject::tr("目标不是常规文件");
    case falcon::desktop::ArchiveError::ZipSlip:
        return QObject::tr("包含不安全路径条目，已拒收");
    case falcon::desktop::ArchiveError::OverEntryLimit:
        return QObject::tr("条目数超出上限");
    case falcon::desktop::ArchiveError::OverSizeLimit:
        return QObject::tr("解压总量超出上限");
    case falcon::desktop::ArchiveError::DiskFull:
        return QObject::tr("磁盘空间不足");
    case falcon::desktop::ArchiveError::ReadFailure:
        return QObject::tr("压缩包读取失败（数据损坏或截断）");
    case falcon::desktop::ArchiveError::WriteFailure:
        return QObject::tr("写盘失败（权限或空间问题）");
    case falcon::desktop::ArchiveError::Cancelled:
        return QObject::tr("已取消");
    }
    return {};
}

/** 人类可读字节数（摘要行「共 X」与条目行共用） */
QString archive_human_bytes(quint64 bytes)
{
    if (bytes >= 1ull << 30) {
        return QObject::tr("%1 GB").arg(
            QString::number(bytes / double(1ull << 30), 'f', 1));
    }
    if (bytes >= 1ull << 20) {
        return QObject::tr("%1 MB").arg(
            QString::number(bytes / double(1ull << 20), 'f', 1));
    }
    if (bytes >= 1ull << 10) {
        return QObject::tr("%1 KB").arg(
            QString::number(bytes / double(1ull << 10), 'f', 1));
    }
    return QObject::tr("%1 B").arg(bytes);
}

/** 详情格文本:协议层节点计数"种子 3 · 连接 10 · DHT 6 · Tracker 3 ·
 *  PEX 1";未上报(单源协议/旧 daemon)返回占位符"—"(空值,与 0 区分——
 *  0 是真实计数)(todo UI-DL-004);来源细分有值才追加,未知来源留空
 *  (todo UI-FIND-002) */
QString peers_cell_text(const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    QString text;
    if (snapshot.num_seeders.has_value()) {
        text = QObject::tr("种子 %1").arg(*snapshot.num_seeders);
    }
    if (snapshot.num_connections.has_value()) {
        if (!text.isEmpty()) {
            text += QStringLiteral(" · ");
        }
        text += QObject::tr("连接 %1").arg(*snapshot.num_connections);
    }
    if (snapshot.num_dht.has_value()) {
        if (!text.isEmpty()) {
            text += QStringLiteral(" · ");
        }
        text += QObject::tr("DHT %1").arg(*snapshot.num_dht);
    }
    if (snapshot.num_tracker.has_value()) {
        if (!text.isEmpty()) {
            text += QStringLiteral(" · ");
        }
        text += QObject::tr("Tracker %1").arg(*snapshot.num_tracker);
    }
    if (snapshot.num_pex.has_value()) {
        if (!text.isEmpty()) {
            text += QStringLiteral(" · ");
        }
        text += QObject::tr("PEX %1").arg(*snapshot.num_pex);
    }
    return text.isEmpty() ? QStringLiteral("—") : text;
}

/** 详情格文本:文件校验"sha-256 · 通过/失败" + 校验值(通过=期望一致
 *  取其一;失败=期望/实际分行);协议层未发布时区分「未设置校验」与
 *  「等待元数据」，不再一律用"—"掩盖状态（UI-UX-005） */
QString verification_cell_text(const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    if (!snapshot.verification.has_value()) {
        const bool metadata_known = snapshot.total_bytes > 0 ||
                                    snapshot.downloaded_bytes > 0 ||
                                    snapshot.status == falcon::TaskStatus::Completed;
        return QString::fromStdString(download_dialog_policy::verification_label(
            download_dialog_policy::verification_state(false, metadata_known, "")));
    }
    const auto& v = *snapshot.verification;
    const QString algo = QString::fromStdString(v.algorithm);
    using VerificationStatus =
        falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot::Status;
    if (v.status == VerificationStatus::InProgress) {
        return algo + QStringLiteral(" · ") + QObject::tr("校验中");
    }
    const bool passed = v.status == VerificationStatus::Passed;
    const QString verdict = passed ? QObject::tr("通过") : QObject::tr("失败");
    QString text = algo + QStringLiteral(" · ") + verdict;
    const QString expected =
        QString::fromStdString(v.expected).toLower();
    const QString calculated =
        QString::fromStdString(v.calculated).toLower();
    if (passed) {
        // 通过:期望与实际一致,展示一份校验值
        text += QLatin1String("\n") + (expected.isEmpty() ? calculated : expected);
    } else {
        text += QLatin1String("\n") + QObject::tr("期望 %1\n实际 %2")
                                       .arg(expected, calculated);
    }
    return text;
}

} // namespace

// ============================================================
// 文件详情
// ============================================================
TaskDetailDialog::TaskDetailDialog(const falcon::daemon::rpc::TaskSnapshot& snapshot,
                                   falcon::desktop::ExtractionService* extraction,
                                   QWidget* parent)
    : QDialog(parent)
    , snapshot_(snapshot)
    , extraction_(extraction)
{
    const QString name = QFileInfo(QString::fromStdString(snapshot.output_path)).fileName();
    setWindowTitle(name.isEmpty() ? tr("文件详情") : name);
    resize(560, 360);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 20);
    layout->setSpacing(12);

    auto* title = new QLabel(windowTitle(), this);
    title->setTextFormat(Qt::PlainText);
    title->setWordWrap(true);
    title->setObjectName("heroTitle");
    layout->addWidget(title);

    // The file name is already the title, so the subtitle shows live status only.
    // 状态恒显；速度/剩余只在下载中且有读数时追加（暂停/完成的秒速与
    // 估算都是噪音，与表格速度列三态同口径）。时长沿用全局 fmt:: 中文
    // 紧凑格式（表格列一致），不复刻原型 HH:MM:SS。
    QString sub_text = semantic::status_display_text(snapshot.status);
    if (snapshot.status == falcon::TaskStatus::Downloading && snapshot.speed > 0) {
        sub_text += QStringLiteral(" · ") + fmt::speed(snapshot.speed);
        if (const QString remaining = fmt::remaining_time(snapshot);
            !remaining.isEmpty()) {
            sub_text += QStringLiteral(" · ") + remaining;
        }
    }
    auto* sub = new QLabel(sub_text, this);
    sub->setObjectName("heroDescription");
    sub->setWordWrap(true);
    layout->addWidget(sub);

    // Unknown totals have no reliable percentage, including paused tasks.
    int percent = 0;
    if (snapshot.total_bytes > 0) {
        const double ratio = static_cast<double>(snapshot.downloaded_bytes)
                             / static_cast<double>(snapshot.total_bytes);
        percent = qRound(qBound(0.0, ratio, 1.0) * 100.0);
        auto* progress = new QProgressBar(this);
        progress->setObjectName("taskDetailProgress");
        progress->setAccessibleName(tr("下载进度"));
        progress->setTextVisible(false);
        progress->setFixedHeight(8);
        progress->setValue(percent);
        layout->addWidget(progress);
    }

    auto* grid = new QGridLayout();
    grid->setSpacing(14);
    auto add_cell = [this, grid](int row, int col, const QString& label, const QString& value) {
        grid->addWidget(info_cell(label, value, this), row, col);
    };
    // 数量格人类可读（原型「380.9 MB」「47.3 MB（12%）」）；未知大小
    // 显示「—」（弹层头注释约定：无数据源显示「—」），已知大小时
    // 已下载格追加整数百分比（与展示的字节数同源自洽，不读 progress 字段）
    add_cell(0, 0, tr("文件大小"), snapshot.total_bytes > 0
                                       ? fmt::bytes(snapshot.total_bytes)
                                       : QStringLiteral("—"));
    // UIP-071: when total size known show 0 B (0%) for 0 bytes downloaded; use dash only when total unknown and 0 downloaded
    QString downloaded_text = (snapshot.total_bytes > 0 || snapshot.downloaded_bytes > 0)
                                  ? fmt::bytes(snapshot.downloaded_bytes)
                                  : QStringLiteral("—");
    if (snapshot.total_bytes > 0) {
        downloaded_text += tr("（%1%）").arg(percent);
    }
    add_cell(0, 1, tr("已下载"), downloaded_text);
    add_cell(1, 0, tr("保存路径"), QString::fromStdString(snapshot.output_path));
    add_cell(1, 1, tr("下载链接"), QString::fromStdString(snapshot.url));
    // Connection sources block with clickable mirror / peer / DHT chips.
    auto* source_cell = new QWidget(this);
    auto* source_layout = new QVBoxLayout(source_cell);
    source_layout->setContentsMargins(0, 0, 0, 0);
    source_layout->setSpacing(4);
    source_layout->addWidget(ui::label(tr("连接来源"), source_cell, "summaryCaption"));
    const bool active = snapshot.status == falcon::TaskStatus::Downloading ||
                        snapshot.status == falcon::TaskStatus::Preparing;
    const ConnectionDetail detail = connection_detail_from_snapshot(snapshot, active);
    const QString task_name = QString::fromStdString(snapshot.output_path);
    source_layout->addWidget(make_connection_chips(
        detail, source_cell,
        [this, task_name, detail](ConnectionDetailDialog::Kind kind) {
            open_connection_detail(kind, task_name, detail, this);
        }));
    source_layout->addWidget(ui::label(peers_cell_text(snapshot), source_cell, "bodyText"));
    grid->addWidget(source_cell, 2, 0);
    add_cell(2, 1, tr("校验"), verification_cell_text(snapshot));
    layout->addLayout(grid);

    // 文件预览（todo F-DL-PREVIEW，用户令 2026-12-03）：四类只读预览；
    // 不适用/失败时自隐藏（has_preview=false 不加进布局，详情页零阻塞）
    auto* preview = new FilePreviewWidget(
        QString::fromStdString(snapshot.output_path), this);
    if (preview->has_preview()) {
        layout->addWidget(preview);
    }

    // 压缩包节（todo F-DL-EXTRACT）：解压入口 + 条目列表；非压缩包/库
    // 未接入时不建，详情页零变化
    build_archive_section(QString::fromStdString(snapshot.output_path));

    layout->addStretch(1);
    auto* cloud = new QPushButton(tr("添加到云盘"), this);
    cloud->setObjectName(QStringLiteral("taskDetailCloudButton"));
    const bool cloud_ready = (snapshot.status == falcon::TaskStatus::Completed);
    cloud->setEnabled(cloud_ready);
    if (!cloud_ready) {
        cloud->setToolTip(tr("下载完成后可上传"));
    }
    // 携带成品文件（todo UI-CLOUD-004）：信号-信号直连带不了参数，
    // lambda reads output_path from snapshot; only completed tasks allowed (UIP-070)
    connect(cloud, &QPushButton::clicked, this, [this]() {
        if (snapshot_.status != falcon::TaskStatus::Completed) {
            return;
        }
        emit add_to_cloud_requested(QString::fromStdString(snapshot_.output_path));
    });
    auto* close = new QPushButton(tr("关闭"), this);
    close->setObjectName("primaryButton");
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    layout->addWidget(dialog_footer(this, QList<QPushButton*>() << cloud << close));
}

void TaskDetailDialog::build_archive_section(const QString& archive_path)
{
    if (!extraction_ || !extraction_->available()
        || !ExtractionService::is_archive_path(archive_path)) {
        return;
    }
    archive_path_ = archive_path;

    auto* section = new QWidget(this);
    auto* v = new QVBoxLayout(section);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(8);

    // 摘要行（列举完成后填「包含 N 个文件，共 X MB」）
    archive_summary_label_ = new QLabel(tr("正在读取压缩包内容…"), section);
    v->addWidget(archive_summary_label_);

    // 条目列表（双击解压单条目；显示上限 2000 行防 UI 卡死）
    archive_entries_ = new QListWidget(section);
    archive_entries_->setVisible(false);
    archive_entries_->setMaximumHeight(180);
    archive_entries_->setUniformItemSizes(true);
    archive_entries_->setToolTip(tr("双击条目解压到所选目录"));
    v->addWidget(archive_entries_);

    // 进度条 + 取消（作业期间出现；总量未知时忙态）
    archive_progress_ = new QProgressBar(section);
    archive_progress_->setVisible(false);
    archive_progress_->setTextVisible(false);
    v->addWidget(archive_progress_);

    auto* button_row = new QHBoxLayout();
    button_row->addStretch(1);
    archive_extract_button_ = new QPushButton(tr("解压到…"), section);
    archive_extract_button_->setObjectName("primaryButton");
    archive_cancel_button_ = new QPushButton(tr("取消解压"), section);
    archive_cancel_button_->setVisible(false);
    button_row->addWidget(archive_extract_button_);
    button_row->addWidget(archive_cancel_button_);
    v->addLayout(button_row);

    auto* dialog_layout = qobject_cast<QVBoxLayout*>(layout());
    if (dialog_layout) {
        dialog_layout->addWidget(section);
    }

    // 「解压到…」→ 选目录起全量作业（服务侧消解同名目录冲突）
    connect(archive_extract_button_, &QPushButton::clicked, this, [this]() {
        const QString dest = QFileDialog::getExistingDirectory(
            this, tr("解压到"),
            ExtractionService::default_dest_for(archive_path_));
        if (dest.isEmpty()) {
            return;
        }
        if (extraction_->extract_to(archive_path_, dest) < 0) {
            QMessageBox::warning(this, tr("解压"),
                                 tr("该压缩包已有解压作业在进行。"));
        }
    });

    connect(archive_cancel_button_, &QPushButton::clicked, this, [this]() {
        if (archive_job_id_ > 0) {
            extraction_->cancel_job(archive_job_id_);
        }
    });

    // 双击条目 → 选目录解压该条目（目录行与占位行无 UserRole，双击无动作）
    connect(archive_entries_, &QListWidget::itemDoubleClicked, this,
            [this](QListWidgetItem* item) {
                if (!item) {
                    return;
                }
                const QString entry = item->data(Qt::UserRole).toString();
                if (entry.isEmpty()) {
                    return;
                }
                const QString dest = QFileDialog::getExistingDirectory(
                    this, tr("解压条目到"),
                    ExtractionService::default_dest_for(archive_path_));
                if (dest.isEmpty()) {
                    return;
                }
                if (extraction_->extract_entry(archive_path_, entry, dest)
                    < 0) {
                    QMessageBox::warning(this, tr("解压"),
                                         tr("该压缩包已有解压作业在进行。"));
                }
            });

    // 作业跟踪：信号挂在应用级服务上（弹层关闭自动断开，不影响在跑作业）
    connect(extraction_, &ExtractionService::job_started, this,
            [this](int job_id, const QString& archive, const QString&) {
                if (archive != archive_path_) {
                    return;
                }
                archive_job_id_ = job_id;
                archive_progress_->setVisible(true);
                archive_progress_->setRange(0, 0); // 总量未知：忙态指示
                archive_cancel_button_->setVisible(true);
                archive_extract_button_->setEnabled(false);
            });
    connect(extraction_, &ExtractionService::job_progress, this,
            [this](int job_id, quint64 done, quint64 total) {
                if (job_id != archive_job_id_ || total == 0) {
                    return;
                }
                archive_progress_->setRange(0, 100);
                archive_progress_->setValue(
                    static_cast<int>(done * 100 / total));
            });
    connect(extraction_, &ExtractionService::job_finished, this,
            [this](int job_id, const QString& archive,
                   falcon::desktop::ArchiveError error, const QString&) {
                if (archive != archive_path_ || job_id != archive_job_id_) {
                    return;
                }
                archive_job_id_ = 0;
                archive_progress_->setVisible(false);
                archive_cancel_button_->setVisible(false);
                archive_extract_button_->setEnabled(true);
                if (error != falcon::desktop::ArchiveError::None
                    && error != falcon::desktop::ArchiveError::Cancelled) {
                    QMessageBox::warning(this, tr("解压失败"),
                                         archive_error_text(error));
                }
            });

    // 异步列举头表（流式遍历可能慢，不阻塞详情页打开；显示失败/空包文案）
    const QString path = archive_path;
    auto* list_watcher = new QFutureWatcher<ArchiveSummary>(this);
    connect(list_watcher, &QFutureWatcher<ArchiveSummary>::finished, this,
            [this, list_watcher]() {
                list_watcher->deleteLater();
                const ArchiveSummary summary = list_watcher->result();
                if (!archive_summary_label_) {
                    return;
                }
                if (summary.entries.isEmpty()) {
                    archive_summary_label_->setText(
                        tr("未能读取内容（压缩包为空、格式不支持或已损坏）"));
                    return;
                }
                QString text = tr("包含 %1 个文件，共 %2")
                    .arg(summary.files)
                    .arg(archive_human_bytes(summary.total_bytes));
                if (summary.skipped_entries > 0) {
                    text += tr("，%1 个不安全条目已跳过")
                        .arg(summary.skipped_entries);
                }
                if (summary.truncated) {
                    text += tr("，列表已截断");
                }
                archive_summary_label_->setText(text);

                constexpr int kShowCap = 2000;
                archive_entries_->setVisible(true);
                const int shown
                    = qMin(summary.entries.size(), kShowCap);
                for (int i = 0; i < shown; ++i) {
                    const ArchiveEntryInfo& entry = summary.entries.at(i);
                    auto* item = new QListWidgetItem(archive_entries_);
                    if (entry.is_dir) {
                        item->setText(QStringLiteral("[")
                                      + tr("目录") + QStringLiteral("] ")
                                      + entry.path);
                        continue;
                    }
                    item->setText(entry.path + QStringLiteral("  (")
                                  + archive_human_bytes(entry.size)
                                  + QChar(')'));
                    item->setData(Qt::UserRole, entry.path);
                }
                if (summary.entries.size() > kShowCap) {
                    new QListWidgetItem(
                        tr("… 其余 %1 条未显示").arg(
                            summary.entries.size() - kShowCap),
                        archive_entries_);
                }
            });
    list_watcher->setFuture(QtConcurrent::run([path]() {
        ArchiveError error = falcon::desktop::ArchiveError::None;
        return ArchiveExtractor::list_entries(path, &error);
    }));
}

} // namespace falcon::desktop::proto
