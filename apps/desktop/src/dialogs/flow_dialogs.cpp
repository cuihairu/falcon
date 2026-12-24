/**
 * @file flow_dialogs.cpp
 * @brief ui-next 六个弹层对话框实现（真实本地动作）
 */

#include "flow_dialogs.hpp"

#include "file_preview.hpp"
#include "../services/account_client.hpp"
#include "../services/extraction_service.hpp"
#include "../services/local_store.hpp"
#include "../services/nearby_browser.hpp"
#include "../widgets/proto_widgets.hpp"
#include "../utils/format_utils.hpp"
#include "../utils/icon_utils.hpp"
#include "../utils/qr_code.hpp"
#include "../utils/status_style.hpp"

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

/** 弹层统一底部按钮行 */
QWidget* dialog_footer(QDialog* dlg, const QList<QPushButton*>& buttons)
{
    auto* row = new QWidget(dlg);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 8, 0, 0);
    layout->addStretch(1);
    for (auto* b : buttons) {
        layout->addWidget(b);
    }
    return row;
}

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

/** 表单分组小标题 */
QLabel* group_label(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setObjectName("sectionLabel");
    QFont f = label->font();
    f.setBold(true);
    label->setFont(f);
    return label;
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
 *  取其一;失败=期望/实际分行);协议层未发布(无校验源/旧 daemon)返回
 *  占位符"—"(todo UI-DL-005) */
QString verification_cell_text(const falcon::daemon::rpc::TaskSnapshot& snapshot)
{
    if (!snapshot.verification.has_value()) {
        return QStringLiteral("—");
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
    setWindowTitle(tr("文件详情"));
    resize(560, 420);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 20);
    layout->setSpacing(12);

    auto* title = new QLabel(tr("文件详情"), this);
    title->setObjectName("heroTitle");
    layout->addWidget(title);

    // 副标题带任务语境（原型屏21「name · 下载中 · 2.7 MB/s · 剩余 00:02:02」）：
    // 状态恒显；速度/剩余只在下载中且有读数时追加（暂停/完成的秒速与
    // 估算都是噪音，与表格速度列三态同口径）。时长沿用全局 fmt:: 中文
    // 紧凑格式（表格列一致），不复刻原型 HH:MM:SS。
    const QString name = QFileInfo(QString::fromStdString(snapshot.output_path)).fileName();
    QString sub_text = name + QStringLiteral(" · ")
        + semantic::status_display_text(snapshot.status);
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
        const int percent = static_cast<int>(
            (snapshot.downloaded_bytes * 100 + snapshot.total_bytes / 2)
            / snapshot.total_bytes);
        downloaded_text += tr("（%1%）").arg(percent);
    }
    add_cell(0, 1, tr("已下载"), downloaded_text);
    add_cell(1, 0, tr("保存路径"), QString::fromStdString(snapshot.output_path));
    add_cell(1, 1, tr("下载链接"), QString::fromStdString(snapshot.url));
    // ui-next 文件详情「连接来源」块：种子/连接/DHT/Tracker/PEX 分项计数
    add_cell(2, 0, tr("连接来源"), peers_cell_text(snapshot));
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

    // 底部主次（原型屏21）：「完成」是主按钮；「添加到云盘」次动作取
    // 朴素样式。原型里更左的「返回」是 demo 页面导航，产品语义由窗口
    // 关闭承担，不复刻。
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
    auto* close = new QPushButton(tr("完成"), this);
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

// ============================================================
// 展示传送码
// ============================================================
ShowCodeDialog::ShowCodeDialog(QWidget* parent, const QString& purpose)
    : QDialog(parent)
    , qr_label_(nullptr)
    , code_label_(nullptr)
    , countdown_label_(nullptr)
    , timer_(nullptr)
    , remaining_seconds_(120)
    , purpose_(purpose)
{
    setWindowTitle(tr("展示传送码"));
    resize(520, 400);
    regenerate();

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 20);
    layout->setSpacing(10);

    auto* title = new QLabel(tr("展示传送码"), this);
    title->setObjectName("heroTitle");
    layout->addWidget(title);
    auto* sub = new QLabel(tr("让对方扫二维码，或把配对码告诉他手动输入——两种方式连的是同一条加密通道。"), this);
    sub->setObjectName("heroDescription");
    sub->setWordWrap(true);
    layout->addWidget(sub);

    qr_label_ = new QLabel(this);
    qr_label_->setAlignment(Qt::AlignCenter);
    qr_label_->setObjectName("summaryCard");
    qr_label_->setFixedSize(184, 184);
    qr_label_->setFrameShape(QFrame::Box);
    qr_label_->setToolTip(tr("这是标准二维码，可用手机相机扫描。"));
    auto* content = new QHBoxLayout();
    content->setSpacing(20);
    content->addWidget(qr_label_, 0, Qt::AlignTop);

    auto* code_panel = new QVBoxLayout();
    code_panel->setSpacing(8);
    auto* code_caption = new QLabel(tr("6 位传送码"), this);
    code_caption->setObjectName("cardInfoLabel");
    code_panel->addWidget(code_caption);

    code_label_ = new QLabel(code_, this);
    code_label_->setObjectName("summaryValue");
    code_label_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    QFont big = code_label_->font();
    big.setPointSizeF(big.pointSizeF() + 12);
    big.setBold(true);
    code_label_->setFont(big);
    code_panel->addWidget(code_label_);

    countdown_label_ = new QLabel(this);
    countdown_label_->setObjectName("sectionLabel");
    countdown_label_->setAlignment(Qt::AlignLeft);
    code_panel->addWidget(countdown_label_);
    auto* privacy = new QLabel(
        tr("一次性 · 配对成功后立即作废\n中继服务器看不到码与密钥"), this);
    privacy->setObjectName("cardInfoLabel");
    privacy->setWordWrap(true);
    code_panel->addWidget(privacy);

    auto* code_actions = new QHBoxLayout();
    copy_button_ = new QPushButton(tr("复制码"), this);
    copy_button_->setObjectName("showCodeCopyButton");
    auto* copy = copy_button_;
    connect(copy, &QPushButton::clicked, this, &ShowCodeDialog::copy_code);
    auto* refresh = new QPushButton(tr("刷新码"), this);
    connect(refresh, &QPushButton::clicked, this, &ShowCodeDialog::refresh_code);
    code_actions->addWidget(copy);
    code_actions->addWidget(refresh);
    code_panel->addLayout(code_actions);
    code_panel->addStretch(1);
    content->addLayout(code_panel, 1);
    layout->addLayout(content);

    layout->addWidget(notice(tr("120 秒内有效；给自己的设备，配对后会出现在跨设备列表。"), this));
    auto* done = new QPushButton(tr("完成"), this);
    done->setObjectName("primaryButton");
    connect(done, &QPushButton::clicked, this, &QDialog::accept);
    layout->addWidget(dialog_footer(this, QList<QPushButton*>() << copy << refresh << done));

    timer_ = new QTimer(this);
    timer_->setInterval(1000);
    connect(timer_, &QTimer::timeout, this, &ShowCodeDialog::tick_countdown);
    timer_->start();
    update_qr();
    render_countdown();
}

void ShowCodeDialog::set_code_provider(CodeProvider provider)
{
    provider_ = std::move(provider);
}

void ShowCodeDialog::regenerate()
{
    remaining_seconds_ = 120;
    fetch_error_.clear();
    if (provider_) {
        // DDC-004a：daemon 真实配对码（pairStart，短阻塞可接受——取码
        // 是用户显式动作）。失败置空码，倒计时位转显错误
        QString error;
        const QString code = provider_(&error);
        if (code.isEmpty()) {
            fetch_error_ = error.isEmpty() ? tr("获取配对码失败") : error;
            code_.clear();
            return;
        }
        code_ = code;
        return;
    }
    code_ = LocalStore::instance().issue_code(purpose_, 120);
}

void ShowCodeDialog::update_qr()
{
    if (!qr_label_) {
        return;
    }
    const QImage image = make_qr_image(code_);
    if (!image.isNull()) {
        qr_label_->setPixmap(QPixmap::fromImage(image).scaled(
            158, 158, Qt::KeepAspectRatio, Qt::FastTransformation));
    } else {
        qr_label_->setText(code_);
    }
}

void ShowCodeDialog::refresh_code()
{
    regenerate();
    timer_->start();
    if (code_label_) code_label_->setText(code_);
    update_qr();
    // UIP-030: first frame renders current remaining seconds (120) without self-decrement
    render_countdown();
}

void ShowCodeDialog::copy_code()
{
    // expired, fetch-failed or empty code never writes clipboard
    if (code_.isEmpty() || remaining_seconds_ <= 0) return;
    QApplication::clipboard()->setText(code_);
}

void ShowCodeDialog::tick_countdown()
{
    if (!code_.isEmpty() && remaining_seconds_ > 0) {
        --remaining_seconds_;
    }
    render_countdown();
}

void ShowCodeDialog::render_countdown()
{
    if (code_.isEmpty()) {
        if (countdown_label_) {
            countdown_label_->setText(fetch_error_.isEmpty()
                ? tr("配对码不可用") : fetch_error_);
        }
        if (copy_button_) copy_button_->setEnabled(false);
        return;
    }
    if (remaining_seconds_ <= 0) {
        timer_->stop();
        if (countdown_label_) countdown_label_->setText(tr("已失效 · 请刷新"));
        if (code_label_) code_label_->setText(tr("已过期"));
        if (qr_label_) qr_label_->clear();
        if (copy_button_) copy_button_->setEnabled(false);
        return;
    }
    if (countdown_label_) {
        countdown_label_->setText(tr("%1 秒后失效").arg(remaining_seconds_));
    }
    if (copy_button_) copy_button_->setEnabled(true);
}

// ============================================================
// 屏幕二维码区域拾取（UI-SEND-007）
// ============================================================
QrRegionPicker::QrRegionPicker(const QPixmap& full_screen, QWidget* parent)
    : QDialog(parent)
    , full_screen_(full_screen)
{
    // 全屏无边框置顶半透明：压暗蒙层 + 拉框，Esc 放弃
    setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint
                   | Qt::Dialog);
    setAttribute(Qt::WA_DeleteOnClose, false);
    setModal(true);
    const QScreen* screen = parent && parent->screen() ? parent->screen()
                                                       : nullptr;
    const QRect area = screen ? screen->geometry()
                              : QGuiApplication::primaryScreen()->geometry();
    setGeometry(area);
    setCursor(Qt::CrossCursor);
    rubber_ = new QRubberBand(QRubberBand::Rectangle, this);
}

void QrRegionPicker::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.fillRect(rect(), QColor(0, 0, 0, 110));  // 蒙层压暗选码区
}

void QrRegionPicker::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape) {
        selected_region_ = QRect();
        reject();
        return;
    }
    QDialog::keyPressEvent(event);
}

void QrRegionPicker::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        origin_ = event->position().toPoint();
        rubber_->setGeometry(QRect(origin_, QSize()));
        rubber_->show();
    }
    QDialog::mousePressEvent(event);
}

void QrRegionPicker::mouseMoveEvent(QMouseEvent* event)
{
    if (rubber_ && rubber_->isVisible()) {
        rubber_->setGeometry(QRect(origin_, event->position().toPoint())
                                 .normalized());
    }
    QDialog::mouseMoveEvent(event);
}

void QrRegionPicker::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && rubber_ && rubber_->isVisible()) {
        selected_region_ = rubber_->geometry();
        rubber_->hide();
        // 拉框过小（<24px）视为误触放弃；否则交选区回调用方解码
        if (selected_region_.width() >= 24 && selected_region_.height() >= 24) {
            accept();
            return;
        }
        selected_region_ = QRect();
    }
    QDialog::mouseReleaseEvent(event);
}

// ============================================================
// 匹配码配对
// ============================================================
PairCodeDialog::PairCodeDialog(QWidget* parent)
    : QDialog(parent)
    , scan_pane_(nullptr)
    , manual_pane_(nullptr)
    , code_edit_(nullptr)
    , scan_code_edit_(nullptr)
    , peer_endpoint_edit_(nullptr)
    , mode_model_(nullptr)
{
    setWindowTitle(tr("匹配码配对"));
    resize(480, 460);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 20);
    layout->setSpacing(12);

    auto* title = new QLabel(tr("连接对方设备"), this);
    title->setObjectName("heroTitle");
    layout->addWidget(title);
    auto* sub = new QLabel(tr("扫码更快，或手动输入对方展示的配对码。两者等价，任选其一。"), this);
    sub->setObjectName("heroDescription");
    sub->setWordWrap(true);
    layout->addWidget(sub);

    // 原型 .pair-tabs：扫码/手输分段（同 share-records segmented_control
    // 惯例——checkable 按钮组 + 隐藏 QComboBox model 双向同步，model 显式
    // hide() 防以 (0,0) 悬在页头）。model 先填项再建分段器（初建即对齐
    // 当前档需要 currentIndex() 有效）；pane 翻转在 pane 建好后接线
    mode_model_ = new QComboBox(this);
    mode_model_->hide();
    mode_model_->addItem(tr("扫码"));
    mode_model_->addItem(tr("手动输入"));
    layout->addWidget(segmented_control(
        mode_model_, QStringList() << tr("扫码") << tr("手动输入"), this));

    // DDC-004a：真实配对走对端 daemon RPC——两种码输入方式共用同一端点
    auto* endpoint_row = new QHBoxLayout();
    auto* endpoint_label = new QLabel(tr("对方端点"), this);
    endpoint_row->addWidget(endpoint_label);
    peer_endpoint_edit_ = new QLineEdit(this);
    peer_endpoint_edit_->setObjectName(QStringLiteral("peerEndpointEdit"));
    peer_endpoint_edit_->setPlaceholderText(tr("对方 daemon 的 RPC 地址，如 127.0.0.1:6800"));
    peer_endpoint_edit_->setText(QStringLiteral("127.0.0.1:6800"));
    endpoint_row->addWidget(peer_endpoint_edit_, 1);
    layout->addLayout(endpoint_row);

    scan_pane_ = new QWidget(this);
    auto* scan_layout = new QVBoxLayout(scan_pane_);
    scan_code_edit_ = new QLineEdit(scan_pane_);
    scan_code_edit_->setObjectName(QStringLiteral("scanCodeEdit"));
    scan_code_edit_->setPlaceholderText(tr("粘贴扫码得到的配对码"));
    scan_code_edit_->setMaxLength(24);

    auto* scan_box = new QFrame(scan_pane_);
    scan_box->setObjectName(QStringLiteral("pairScanBox"));
    auto* scan_box_layout = new QVBoxLayout(scan_box);
    scan_box_layout->setContentsMargins(20, 20, 20, 20);
    scan_box_layout->setSpacing(8);
    auto* scan_title = new QLabel(tr("在屏幕上框选对方的二维码"), scan_box);
    scan_title->setAlignment(Qt::AlignCenter);
    scan_box_layout->addWidget(scan_title);
    auto* scan_hint = new QLabel(
        tr("扫码会自动填入配对码，与手动输入等价。"), scan_box);
    scan_hint->setObjectName("cardInfoLabel");
    scan_hint->setWordWrap(true);
    scan_hint->setAlignment(Qt::AlignCenter);
    scan_box_layout->addWidget(scan_hint);

    // UI-SEND-007：桌面直接读取屏上展示码——拉框截取 → 本地解码 → 与手输同流程
    auto* screen_button = new QPushButton(tr("截取屏幕二维码"), scan_box);
    screen_button->setObjectName(QStringLiteral("screenScanButton"));
    screen_button->setCursor(Qt::PointingHandCursor);
    connect(screen_button, &QPushButton::clicked,
            this, &PairCodeDialog::pick_from_screen);
    scan_box_layout->addWidget(screen_button, 0, Qt::AlignHCenter);
    scan_layout->addWidget(scan_box);
    // UIP-028: scanned/pasted pair code visible and editable before Connect, no longer written to a hidden input
    auto* recognized_label = new QLabel(tr("识别/粘贴到的配对码"), scan_pane_);
    recognized_label->setObjectName("cardInfoLabel");
    scan_layout->addWidget(recognized_label);
    scan_layout->addWidget(scan_code_edit_);
    auto* paste_button = new QPushButton(tr("从剪贴板粘贴配对码"), scan_pane_);
    paste_button->setObjectName("toolButton");
    paste_button->setCursor(Qt::PointingHandCursor);
    connect(paste_button, &QPushButton::clicked, this, &PairCodeDialog::paste_from_clipboard);
    scan_layout->addWidget(paste_button, 0, Qt::AlignHCenter);
    scan_layout->addStretch(1);
    layout->addWidget(scan_pane_);

    manual_pane_ = new QWidget(this);
    auto* manual_layout = new QVBoxLayout(manual_pane_);
    code_edit_ = new QLineEdit(manual_pane_);
    code_edit_->setObjectName(QStringLiteral("codeEdit"));
    code_edit_->setPlaceholderText(tr("输入对方展示的配对码"));
    code_edit_->setMaxLength(24);
    manual_layout->addWidget(code_edit_);
    auto* hint = new QLabel(tr("码在 120 秒内有效 · 错码/过期/重放都会被对方拒绝并给出原因"), manual_pane_);
    hint->setObjectName("summaryCaption");
    manual_layout->addWidget(hint);
    manual_layout->addStretch(1);
    layout->addWidget(manual_pane_);
    manual_pane_->hide();

    // pane 翻转挂 model（分段器点击与 set_scan/manual_mode 同走一条路）
    connect(mode_model_, &QComboBox::currentIndexChanged, this,
            [this](int index) {
                if (index == 1) {
                    scan_pane_->hide();
                    manual_pane_->show();
                    code_edit_->setFocus();
                } else {
                    scan_pane_->show();
                    manual_pane_->hide();
                }
            });

    pair_status_label_ = new QLabel(this);
    pair_status_label_->setObjectName(QStringLiteral("pairStatusLabel"));
    pair_status_label_->setProperty("class", "workspaceMeta");
    pair_status_label_->setWordWrap(true);
    pair_status_label_->setVisible(true);
    layout->addWidget(pair_status_label_);

    auto* cancel = new QPushButton(tr("取消"), this);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect_button_ = new QPushButton(tr("连接"), this);
    connect_button_->setObjectName("primaryButton");
    connect(connect_button_, &QPushButton::clicked, this, &PairCodeDialog::emit_connect);
    layout->addWidget(dialog_footer(this, QList<QPushButton*>() << cancel << connect_button_));
}

void PairCodeDialog::set_peer_endpoint(const QString& endpoint)
{
    if (peer_endpoint_edit_ && !endpoint.trimmed().isEmpty()) peer_endpoint_edit_->setText(endpoint.trimmed());
}

void PairCodeDialog::apply_scanned_code(const QString& code)
{
    set_scan_mode();
    if (scan_code_edit_) {
        scan_code_edit_->setText(code);
    }
    if (code_edit_) {
        code_edit_->setText(code);  // 两框同填：任一模式下走同一 emit_connect
    }
    if (scan_code_edit_) scan_code_edit_->setFocus();
}

void PairCodeDialog::pick_from_screen()
{
    QScreen* screen = QWidget::screen() ? QWidget::screen()
                                        : QGuiApplication::primaryScreen();
    if (!screen) {
        QMessageBox::information(this, tr("匹配码"), tr("当前环境没有可截取的屏幕。"));
        return;
    }
    // 先把本体撤出屏幕再截屏，避免框住自己
    hide();
    QApplication::processEvents(QEventLoop::AllEvents, 60);
    const QPixmap full = screen->grabWindow(0);
    show();
    if (full.isNull()) {
        QMessageBox::information(this, tr("匹配码"),
                                 tr("当前环境无法截屏，请手动输入 6 位码。"));
        return;
    }
    QrRegionPicker picker(full, this);
    if (picker.exec() != QDialog::Accepted) {
        return;
    }
    const QRect logical = picker.selected_region();
    if (logical.isEmpty()) {
        return;
    }
    // 快照是设备像素：按 DPR 把逻辑选区换算过去再裁
    const qreal dpr = full.devicePixelRatio() > 0 ? full.devicePixelRatio() : 1.0;
    const QImage shot = full.copy(
        QRect(static_cast<int>(logical.x() * dpr),
              static_cast<int>(logical.y() * dpr),
              static_cast<int>(logical.width() * dpr),
              static_cast<int>(logical.height() * dpr))).toImage();
    const QString code = decode_qr_image(shot);
    if (code.isEmpty()) {
        QMessageBox::warning(this, tr("匹配码"),
                             tr("选区内没有识别到二维码，请重试或手动输入。"));
        return;
    }
    apply_scanned_code(code);
}

void PairCodeDialog::set_scan_mode()
{
    // 经 model 切：分段高亮跟随程序化切换（apply_scanned_code 路径）
    mode_model_->setCurrentIndex(0);
}

void PairCodeDialog::set_manual_mode()
{
    mode_model_->setCurrentIndex(1);
}

void PairCodeDialog::paste_from_clipboard()
{
    const QString text = QApplication::clipboard()->text().trimmed();
    if (text.isEmpty()) {
        QMessageBox::information(this, tr("匹配码"), tr("剪贴板中没有内容。"));
        return;
    }
    if (scan_code_edit_) {
        scan_code_edit_->setText(text);
    }
    if (code_edit_) {
        code_edit_->setText(text);
    }
    if (scan_code_edit_) scan_code_edit_->setFocus();
}

void PairCodeDialog::emit_connect()
{
    // 两个模式共用同一串码：取当前可见输入框
    QString code = (scan_pane_ && scan_pane_->isVisible())
                       ? scan_code_edit_->text().trimmed()
                       : code_edit_->text().trimmed();
    code.remove(QStringLiteral(" "));
    if (code.isEmpty()) {
        QMessageBox::warning(this, tr("匹配码"), tr("请输入对方展示的配对码。"));
        return;
    }
    const QString endpoint =
        peer_endpoint_edit_ ? peer_endpoint_edit_->text().trimmed() : QString();
    if (endpoint.isEmpty()) {
        QMessageBox::warning(this, tr("匹配码"),
                             tr("请填写对方 daemon 的 RPC 端点（如 127.0.0.1:6800）。"));
        return;
    }
    // DDC-004a：码的真实性由对端 daemon 码窗裁决（错误/过期/重放均在
    // 对端失败并回可读原因），本地只做非空粗检
    // UIP-029: do not close immediately; MainWindow calls accept() when async pairing succeeds;
    // failure reason shown via show_pair_error inside original dialog, Cancel always closes.
    emit connect_requested(code, endpoint);
}

void PairCodeDialog::set_connecting(bool connecting)
{
    if (connect_button_) connect_button_->setEnabled(!connecting);
    if (pair_status_label_) {
        pair_status_label_->setText(connecting ? tr("正在连接并配对，请稍候…") : QString());
        pair_status_label_->setStyleSheet(connecting ? QStringLiteral("color: #78716c;") : QString());
        pair_status_label_->setVisible(true);
    }
}

void PairCodeDialog::show_pair_error(const QString& reason)
{
    if (connect_button_) connect_button_->setEnabled(true);
    if (pair_status_label_) {
        pair_status_label_->setText(reason);
        pair_status_label_->setStyleSheet(QStringLiteral("color: #dc2626;"));
        pair_status_label_->setVisible(true);
    }
}

// ============================================================
// 添加 NAS 节点
// ============================================================
AddNodeDialog::AddNodeDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("添加存储节点"));
    resize(560, 520);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 20);
    layout->setSpacing(12);

    auto* title = new QLabel(tr("添加存储节点"), this);
    title->setObjectName("heroTitle");
    layout->addWidget(title);
    auto* sub = new QLabel(tr("选择预设可自动填入参数，也可自定义；配置保存在本机。"), this);
    sub->setObjectName("heroDescription");
    layout->addWidget(sub);

    auto* presets = section_card(tr("预设"), this);
    auto* presets_layout = qobject_cast<QVBoxLayout*>(presets->layout());
    auto* preset_row = new QHBoxLayout();
    preset_row->setSpacing(6);
    const QStringList preset_names{
        tr("自定义"), tr("飞牛 NAS"), tr("OpenWrt"), tr("S3 兼容"),
        tr("SFTP 服务器"), tr("SMB 共享"), tr("Falcon Daemon")
    };
    for (const QString& text : preset_names) {
        auto* button = new QPushButton(text, presets);
        connect(button, &QPushButton::clicked, this, [this, text]() { apply_preset(text); });
        preset_buttons_.append(button);
        preset_row->addWidget(button);
    }
    preset_row->addStretch(1);
    presets_layout->addLayout(preset_row);
    layout->addWidget(presets);

    auto* params = section_card(tr("连接参数"), this);
    auto* params_layout = qobject_cast<QVBoxLayout*>(params->layout());
    auto* form = new QGridLayout();
    form->setSpacing(8);
    auto add_field = [this, form, params](int row, const QString& label, QLineEdit*& edit,
                                          const QString& placeholder) {
        form->addWidget(group_label(label, params), row, 0);
        edit = new QLineEdit(params);
        edit->setPlaceholderText(placeholder);
        form->addWidget(edit, row, 1);
    };
    add_field(0, tr("名称"), name_edit_, tr("例：书房 NAS"));
    add_field(1, tr("协议"), protocol_edit_, tr("WebDAV / SMB / SFTP / S3 / FalconDaemon"));
    add_field(2, tr("Endpoint"), endpoint_edit_, tr("https://192.168.1.20:5006"));
    add_field(3, tr("Access Key"), access_key_edit_, tr("用户名 / AK"));
    add_field(4, tr("Secret Key"), secret_key_edit_, tr("密码 / SK"));
    // UIP-044: password / Secret Key / RPC token masked by default, matching prototype type=password
    secret_key_edit_->setEchoMode(QLineEdit::Password);
    add_field(5, tr("区域"), region_edit_, tr("区域（例如 us-east-1）"));
    add_field(6, tr("Bucket"), bucket_edit_, tr("S3 存储桶名称"));
    params_layout->addLayout(form);
    layout->addWidget(params);

    // Discovery-backed drafts are only saveable after a successful test of the
    // exact current form. Any edit invalidates that result.
    const auto invalidate_verification = [this] {
        if (discovered_storage_) set_connection_verified(false);
    };
    for (auto* edit : {name_edit_, protocol_edit_, endpoint_edit_, access_key_edit_,
                       secret_key_edit_, region_edit_, bucket_edit_}) {
        connect(edit, &QLineEdit::textEdited, this, invalidate_verification);
    }

    // 原型 .btn.ghost:透明底无边框 text-2 字(同 trash 页 ghost danger 钮)
    auto* test = new QPushButton(tr("测试连接"), this);
    test->setObjectName("toolButton");
    connect(test, &QPushButton::clicked, this, &AddNodeDialog::emit_test);
    save_button_ = new QPushButton(tr("保存配置"), this);
    save_button_->setObjectName("primaryButton");
    connect(save_button_, &QPushButton::clicked, this, &AddNodeDialog::emit_save);
    auto* cancel = new QPushButton(tr("取消"), this);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    layout->addWidget(dialog_footer(this, QList<QPushButton*>() << cancel << test << save_button_));
}

void AddNodeDialog::apply_discovered_storage(const NearbyDevice& device)
{
    const auto draft = discovered_storage_draft(device);
    if (draft.protocol.isEmpty() || draft.endpoint.isEmpty()) return;

    discovered_storage_ = true;
    name_edit_->setText(draft.name);
    protocol_edit_->setText(draft.protocol);
    // The announced service type is a storage protocol. Locking this field
    // prevents a discovered NAS candidate from becoming a FalconDaemon task
    // dispatch node through the same dialog.
    protocol_edit_->setReadOnly(true);
    protocol_edit_->setEnabled(false);
    for (auto* button : preset_buttons_) button->setEnabled(false);
    endpoint_edit_->setText(draft.endpoint);
    access_key_edit_->clear();
    secret_key_edit_->clear();
    region_edit_->clear();
    bucket_edit_->clear();
    set_connection_verified(false);
}

void AddNodeDialog::set_connection_verified(bool verified)
{
    connection_verified_ = verified;
    if (save_button_) save_button_->setEnabled(!discovered_storage_ || verified);
}

void AddNodeDialog::apply_preset(const QString& preset)
{
    // A discovered storage candidate must not be switched to a preset with
    // task dispatch capability (Falcon Daemon) or another announced service.
    if (discovered_storage_) return;
    if (preset == tr("自定义")) {
        // UIP-045: switching back to custom manual entry clears preset template fields and resets protocol to WebDAV
        name_edit_->clear();
        protocol_edit_->setText(QStringLiteral("WebDAV"));
        endpoint_edit_->clear();
        access_key_edit_->clear();
        secret_key_edit_->clear();
        region_edit_->clear();
        bucket_edit_->clear();
    } else if (preset == tr("飞牛 NAS")) {
        protocol_edit_->setText(QStringLiteral("WebDAV"));
        endpoint_edit_->setText(QStringLiteral("https://192.168.1.20:5006"));
        name_edit_->setText(QStringLiteral("飞牛 NAS"));
    } else if (preset == tr("OpenWrt")) {
        protocol_edit_->setText(QStringLiteral("Samba"));
        endpoint_edit_->setText(QStringLiteral("smb://192.168.1.1"));
        name_edit_->setText(QStringLiteral("OpenWrt 路由"));
    } else if (preset == tr("S3 兼容")) {
        protocol_edit_->setText(QStringLiteral("S3"));
        endpoint_edit_->setText(QStringLiteral("https://s3.example.com"));
        name_edit_->setText(QStringLiteral("S3 节点"));
    } else if (preset == tr("Falcon Daemon")) {
        // 协议 FalconDaemon：endpoint 为 RPC 地址（NAS 镜像默认 6800/jsonrpc），
        // Secret Key 填 RPC token（rpc.secret），其余字段不适用留空
        protocol_edit_->setText(QStringLiteral("FalconDaemon"));
        endpoint_edit_->setText(QStringLiteral("http://192.168.1.20:6800/jsonrpc"));
        name_edit_->setText(QStringLiteral("Falcon Daemon 节点"));
    } else if (preset == tr("SFTP 服务器")) {
        // 协议 SFTP：endpoint 为 sftp:// 地址（端口省略 = 22），
        // Access Key = 用户名，Secret Key = 密码（或留空走本机密钥）
        protocol_edit_->setText(QStringLiteral("SFTP"));
        endpoint_edit_->setText(QStringLiteral("sftp://192.168.1.20"));
        name_edit_->setText(QStringLiteral("SFTP 节点"));
    } else if (preset == tr("SMB 共享")) {
        // 协议 SMB：endpoint 为 smb:// 地址（URL 首段路径 = 共享名，
        // 端口省略 = 445），Access Key = 用户名，Secret Key = 密码，
        // Region = 域（可空）
        protocol_edit_->setText(QStringLiteral("SMB"));
        endpoint_edit_->setText(QStringLiteral("smb://192.168.1.20/share"));
        name_edit_->setText(QStringLiteral("SMB 节点"));
    }
}

NodeDraft AddNodeDialog::draft() const
{
    NodeDraft d;
    d.name = name_edit_->text().trimmed();
    d.protocol = protocol_edit_->text().trimmed();
    d.endpoint = endpoint_edit_->text().trimmed();
    d.access_key = access_key_edit_->text().trimmed();
    d.secret_key = secret_key_edit_->text().trimmed();
    d.region = region_edit_->text().trimmed();
    d.bucket = bucket_edit_->text().trimmed();
    return d;
}

void AddNodeDialog::emit_test()
{
    const NodeDraft d = draft();
    if (d.protocol.isEmpty() || d.endpoint.isEmpty()) {
        QMessageBox::warning(this, tr("测试连接"), tr("协议与 Endpoint 不能为空。"));
        return;
    }
    if (discovered_storage_ && !is_discovered_storage_protocol(d.protocol)) {
        QMessageBox::warning(this, tr("测试连接"),
                             tr("发现的存储只能使用公告的存储协议，不能切换为任务节点协议。"));
        return;
    }
    set_connection_verified(false);
    emit test_connection_requested(d);
}

void AddNodeDialog::emit_save()
{
    const NodeDraft d = draft();
    if (d.name.isEmpty() || d.protocol.isEmpty() || d.endpoint.isEmpty()) {
        QMessageBox::warning(this, tr("保存配置"), tr("名称、协议与 Endpoint 不能为空。"));
        return;
    }
    if (discovered_storage_) {
        if (!is_discovered_storage_protocol(d.protocol)) {
            QMessageBox::warning(this, tr("保存配置"),
                                 tr("发现的存储不能保存为可执行任务的节点协议。"));
            return;
        }
        if (!connection_verified_) {
            QMessageBox::warning(this, tr("保存配置"),
                                 tr("请先通过测试连接完成认证，未认证的存储不会保存。"));
            return;
        }
    }
    emit save_requested(d);
    accept();
}

// ============================================================
// 向 Falcon Daemon 节点下发任务
// ============================================================
DispatchTaskDialog::DispatchTaskDialog(const QString& node_name,
                                       QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("向 %1 下发任务").arg(node_name));
    resize(520, 300);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 20);
    layout->setSpacing(12);

    auto* title = new QLabel(tr("向 %1 下发任务").arg(node_name), this);
    title->setObjectName("heroTitle");
    layout->addWidget(title);
    auto* sub = new QLabel(tr("任务由节点侧 Falcon Daemon 执行并落盘到该节点的保存目录，"
                              "桌面端退出不影响下载。"), this);
    sub->setObjectName("heroDescription");
    sub->setWordWrap(true);
    layout->addWidget(sub);

    auto* params = section_card(tr("任务参数"), this);
    auto* params_layout = qobject_cast<QVBoxLayout*>(params->layout());
    auto* form = new QGridLayout();
    form->setSpacing(8);
    form->addWidget(group_label(tr("下载 URL"), params), 0, 0);
    url_edit_ = new QLineEdit(params);
    url_edit_->setPlaceholderText(tr("https://example.com/file.zip"));
    form->addWidget(url_edit_, 0, 1);
    form->addWidget(group_label(tr("保存目录"), params), 1, 0);
    directory_edit_ = new QLineEdit(params);
    // NAS 镜像默认下载卷（compose 部署约定，todo NAS-003）
    directory_edit_->setText(QStringLiteral("/downloads"));
    form->addWidget(directory_edit_, 1, 1);
    params_layout->addLayout(form);
    layout->addWidget(params);

    auto* dispatch = new QPushButton(tr("下发"), this);
    dispatch->setObjectName("primaryButton");
    connect(dispatch, &QPushButton::clicked, this, &DispatchTaskDialog::emit_dispatch);
    auto* cancel = new QPushButton(tr("取消"), this);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    layout->addWidget(dialog_footer(this, QList<QPushButton*>() << cancel << dispatch));

    url_edit_->setFocus();
}

void DispatchTaskDialog::emit_dispatch()
{
    const QString url = url_edit_->text().trimmed();
    const QString dir = directory_edit_->text().trimmed();
    if (url.isEmpty()) {
        QMessageBox::warning(this, tr("下发任务"), tr("下载 URL 不能为空。"));
        return;
    }
    if (dir.isEmpty()) {
        QMessageBox::warning(this, tr("下发任务"), tr("保存目录不能为空。"));
        return;
    }
    emit dispatch_requested(url, dir);
    accept();
}

// ============================================================
// 登录
// ============================================================
LoginDialog::LoginDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("欢迎登录 Falcon"));
    resize(460, 414);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 20);
    layout->setSpacing(12);

    // Use the same brand mark as the application toolbar.
    auto* logo_row = new QWidget(this);
    auto* logo_layout = new QHBoxLayout(logo_row);
    logo_layout->setContentsMargins(0, 8, 0, 0);
    logo_layout->addStretch(1);
    auto* mark = new QLabel(logo_row);
    mark->setObjectName("loginMark");
    mark->setFixedSize(22, 22);
    mark->setPixmap(QIcon(":/icons/falcon.svg").pixmap(22, 22));
    logo_layout->addWidget(mark);
    logo_layout->addSpacing(8);
    auto* title = new QLabel(tr("Falcon"), logo_row);
    title->setObjectName("heroTitle");
    logo_layout->addWidget(title);
    logo_layout->addStretch(1);
    layout->addWidget(logo_row);
    sub_ = new QLabel(tr("本地会话演示：验证码在本机生成，登录后资料保存在本机。"), this);
    sub_->setObjectName("heroDescription");
    sub_->setAlignment(Qt::AlignCenter);
    sub_->setWordWrap(true);
    layout->addWidget(sub_);

    auto* identity = section_card(QString(), this);
    auto* identity_box = qobject_cast<QVBoxLayout*>(identity->layout());
    layout->addWidget(identity);
    identity_label_ = group_label(tr("手机号"), this);
    identity_box->addWidget(identity_label_);
    phone_edit_ = new QLineEdit(this);
    phone_edit_->setPlaceholderText(tr("请输入手机号"));
    identity_box->addWidget(phone_edit_);

    auto* verification = section_card(QString(), this);
    auto* verification_box = qobject_cast<QVBoxLayout*>(verification->layout());
    layout->addWidget(verification);
    verification_box->addWidget(group_label(tr("验证码"), this));
    auto* code_row = new QHBoxLayout();
    code_edit_ = new QLineEdit(this);
    code_edit_->setPlaceholderText(tr("请输入 6 位验证码"));
    code_edit_->setMaxLength(7);
    code_row->addWidget(code_edit_, 1);
    auto* request = new QPushButton(tr("获取验证码"), this);
    connect(request, &QPushButton::clicked, this, &LoginDialog::request_code);
    code_row->addWidget(request);
    verification_box->addLayout(code_row);

    code_hint_ = new QLabel(this);
    code_hint_->setObjectName("summaryCaption");
    layout->addWidget(code_hint_);

    auto* login = new QPushButton(tr("登录 / 注册"), this);
    login->setObjectName("primaryButton");
    connect(login, &QPushButton::clicked, this, &LoginDialog::emit_login);
    layout->addWidget(login);
    notice_label_ = notice(tr("云端账号服务需后端接入；此处建立的是本地会话。"), this);
    layout->addWidget(notice_label_);
    auto* cancel = new QPushButton(tr("取消"), this);
    cancel->setObjectName("quietAction");
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    layout->addWidget(cancel, 0, Qt::AlignCenter);
}

void LoginDialog::set_account_client(falcon::desktop::AccountClient* client)
{
    account_client_ = client;
    account_mode_ = client != nullptr;
    if (!account_mode_) {
        return;
    }
    // 切到账号链路：邮箱 + 邮箱验证注册/登录
    identity_label_->setText(tr("邮箱"));
    phone_edit_->setPlaceholderText(tr("请输入邮箱（未注册自动创建账号）"));
    code_hint_->clear();
    sub_->setText(tr("登录后可管理好友、分享组和已绑定设备。"));
    // notice() 的正文 QLabel 开了 wordWrap（图标标签没开）——按此特征定位
    for (QLabel* label : notice_label_->findChildren<QLabel*>()) {
        if (label->wordWrap()) {
            label->setText(tr("账号数据由 falcon-accountd 服务端管理；本地仅保存访问令牌。"));
            break;
        }
    }
    QObject::connect(account_client_, &falcon::desktop::AccountClient::code_sent,
                     this, [this] {
                         code_hint_->setText(
                             tr("验证码已发送，请查收邮件（有效期几分钟）。"));
                     });
    QObject::connect(account_client_, &falcon::desktop::AccountClient::signed_in,
                     this, [this](const falcon::desktop::AccountIdentity& identity) {
                         code_hint_->clear();
                         emit login_succeeded(identity.email);
                         accept();
                     });
    QObject::connect(account_client_,
                     &falcon::desktop::AccountClient::account_failed,
                     this, [this](const QString& code, const QString& message) {
                         code_hint_->setText(
                             tr("%1：%2").arg(code.isEmpty() ? tr("失败") : code, message));
                     });
}

void LoginDialog::request_code()
{
    if (account_mode_) {
        const QString email = phone_edit_->text().trimmed();
        if (!email.contains(QLatin1Char('@')) || !email.contains(QLatin1Char('.'))) {
            QMessageBox::warning(this, tr("获取验证码"), tr("请输入有效邮箱地址。"));
            return;
        }
        code_hint_->setText(tr("正在发送验证码…"));
        account_client_->request_code(email, QStringLiteral("register"));
        return;
    }
    if (phone_edit_->text().trimmed().size() < 6) {
        QMessageBox::warning(this, tr("获取验证码"), tr("请输入有效手机号（至少 6 位）。"));
        return;
    }
    const QString code = LocalStore::instance().issue_code(QStringLiteral("login"), 120);
    code_hint_->setText(tr("本地验证码：%1（120 秒内有效）").arg(code));
}

void LoginDialog::emit_login()
{
    const QString account = phone_edit_->text().trimmed();
    const QString code = code_edit_->text().trimmed();
    if (account_mode_) {
        if (!account.contains(QLatin1Char('@')) || code.size() < 4) {
            QMessageBox::warning(this, tr("登录"), tr("请输入有效邮箱和验证码。"));
            return;
        }
        // purpose=register：服务端按邮箱是否已存在自动取回或新建（UI-ACC-001）
        account_client_->verify_code(account, code, QStringLiteral("register"));
        return;
    }
    if (!LocalStore::instance().login(account, code)) {
        QMessageBox::warning(this, tr("登录"), tr("手机号无效或验证码错误/已过期。"));
        return;
    }
    emit login_succeeded(account);
    accept();
}

// ============================================================
// 编辑资料
// ============================================================
EditProfileDialog::EditProfileDialog(falcon::desktop::AccountClient* account_client,
                                     QWidget* parent)
    : QDialog(parent)
    , nickname_edit_(nullptr)
    , account_client_(account_client)
{
    setWindowTitle(tr("编辑资料"));
    resize(460, 414);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 20);
    layout->setSpacing(12);

    auto* title = new QLabel(tr("编辑资料"), this);
    title->setObjectName("heroTitle");
    layout->addWidget(title);
    const bool cloud_profile = account_client_ != nullptr
                               && account_client_->is_signed_in();
    auto* sub = new QLabel(cloud_profile
                               ? tr("昵称与头像同步到账号，可导入本机昵称。")
                               : tr("昵称在好友、分享组与分享记录中显示，保存在本机。"), this);
    sub->setObjectName("heroDescription");
    sub->setWordWrap(true);
    layout->addWidget(sub);

    // 原型 .avatar.lg：60×60 圆 accent-soft 盘 + accent 首字母（同
    // social_pages person_row 大盘与账号页资料行；旧 #summaryValue 48×48
    // 方形字符无盘底）。原型同位还有「更换头像」.btn sm——生产 LocalProfile
    // 无 avatar 字段，登记差异不挂死按钮
    const QString local_nickname = LocalStore::instance().profile().nickname;
    const QString nickname = cloud_profile
                                 ? (account_client_->identity().nickname.isEmpty()
                                        ? local_nickname
                                        : account_client_->identity().nickname)
                                 : local_nickname;
    auto* avatar = new QLabel(nickname.isEmpty() ? QStringLiteral("?")
                                                 : nickname.left(1).toUpper(),
                              this);
    avatar->setFixedSize(60, 60);
    avatar->setAlignment(Qt::AlignCenter);
    avatar->setObjectName("avatarPlate");
    avatar->setProperty("avatarLg", true);
    avatar->setAttribute(Qt::WA_StyledBackground, true);
    auto* avatar_row = new QHBoxLayout();
    avatar_row->addStretch(1);
    avatar_row->addWidget(avatar);
    avatar_row->addStretch(1);
    layout->addLayout(avatar_row);

    layout->addWidget(group_label(tr("昵称"), this));
    nickname_edit_ = new QLineEdit(this);
    nickname_edit_->setObjectName("profileNicknameEdit");
    nickname_edit_->setText(nickname);
    layout->addWidget(nickname_edit_);

    if (cloud_profile) {
        auto* actions = new QHBoxLayout();
        auto* import_local = new QPushButton(tr("导入本机昵称"), this);
        import_local->setObjectName("importLocalProfileButton");
        connect(import_local, &QPushButton::clicked, this, [this, local_nickname]() {
            nickname_edit_->setText(local_nickname);
        });
        auto* choose_avatar = new QPushButton(tr("选择头像图片…"), this);
        choose_avatar->setObjectName("chooseProfileAvatarButton");
        connect(choose_avatar, &QPushButton::clicked, this, [this, choose_avatar]() {
            const QString path = QFileDialog::getOpenFileName(
                this, tr("选择头像图片"), QString(),
                tr("图片文件 (*.png *.jpg *.jpeg *.webp *.bmp)"));
            if (!path.isEmpty()) {
                avatar_file_path_ = path;
                choose_avatar->setText(QFileInfo(path).fileName());
            }
        });
        actions->addWidget(import_local);
        actions->addWidget(choose_avatar);
        layout->addLayout(actions);
    }

    layout->addWidget(group_label(tr("Falcon ID"), this));
    const QString profile_id = cloud_profile
                                   ? account_client_->identity().falcon_id
                                   : LocalStore::instance().profile().id;
    auto* id = new QLineEdit(profile_id, this);
    id->setObjectName("profileIdEdit");
    id->setReadOnly(true);
    layout->addWidget(id);
    auto* id_note = new QLabel(tr("ID 由系统生成，不可修改"), this);
    id_note->setObjectName("summaryCaption");
    layout->addWidget(id_note);

    auto* cancel = new QPushButton(tr("取消"), this);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    auto* save = new QPushButton(tr("保存"), this);
    save->setObjectName("primaryButton");
    connect(save, &QPushButton::clicked, this, &EditProfileDialog::emit_save);
    layout->addWidget(dialog_footer(this, QList<QPushButton*>() << cancel << save));
}

void EditProfileDialog::emit_save()
{
    const QString nickname = nickname_edit_->text().trimmed();
    if (nickname.isEmpty()) {
        QMessageBox::warning(this, tr("编辑资料"), tr("昵称不能为空。"));
        return;
    }
    if (account_client_ != nullptr && account_client_->is_signed_in()) {
        if (nickname != account_client_->identity().nickname) {
            account_client_->set_nickname(nickname);
        }
        if (!avatar_file_path_.isEmpty()) {
            account_client_->upload_avatar(avatar_file_path_);
        }
    } else {
        LocalProfile profile = LocalStore::instance().profile();
        profile.nickname = nickname;
        LocalStore::instance().save_profile(profile);
    }
    accept();
}

// ============================================================
// 换邮箱
// ============================================================
ChangeEmailDialog::ChangeEmailDialog(falcon::desktop::AccountClient* account_client,
                                     QWidget* parent)
    : QDialog(parent)
    , account_client_(account_client)
{
    setWindowTitle(tr("更换绑定邮箱"));
    resize(440, 360);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 20);
    layout->setSpacing(12);
    auto* title = new QLabel(tr("更换绑定邮箱"), this);
    title->setObjectName("heroTitle");
    layout->addWidget(title);
    auto* description = new QLabel(
        tr("先验证当前邮箱，再验证新邮箱。验证完成后 Falcon ID 与账号资料保持不变。"),
        this);
    description->setObjectName("heroDescription");
    description->setWordWrap(true);
    layout->addWidget(description);

    layout->addWidget(group_label(tr("新邮箱"), this));
    new_email_edit_ = new QLineEdit(this);
    new_email_edit_->setObjectName("changeEmailAddressEdit");
    new_email_edit_->setPlaceholderText(tr("name@example.com"));
    layout->addWidget(new_email_edit_);
    layout->addWidget(group_label(tr("当前邮箱验证码"), this));
    old_code_edit_ = new QLineEdit(this);
    old_code_edit_->setObjectName("changeEmailOldCodeEdit");
    old_code_edit_->setMaxLength(12);
    layout->addWidget(old_code_edit_);
    layout->addWidget(group_label(tr("新邮箱验证码"), this));
    new_code_edit_ = new QLineEdit(this);
    new_code_edit_->setObjectName("changeEmailNewCodeEdit");
    new_code_edit_->setMaxLength(12);
    new_code_edit_->setEnabled(false);
    layout->addWidget(new_code_edit_);

    status_label_ = new QLabel(this);
    status_label_->setObjectName("summaryCaption");
    status_label_->setWordWrap(true);
    layout->addWidget(status_label_);

    auto* footer = new QHBoxLayout();
    auto* cancel = new QPushButton(tr("取消"), this);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    advance_button_ = new QPushButton(tr("发送当前邮箱验证码"), this);
    advance_button_->setObjectName("primaryButton");
    connect(advance_button_, &QPushButton::clicked,
            this, &ChangeEmailDialog::advance);
    footer->addWidget(cancel);
    footer->addWidget(advance_button_);
    layout->addLayout(footer);

    if (account_client_ != nullptr) {
        connect(account_client_, &falcon::desktop::AccountClient::email_change_requested, this,
                [this]() {
                    set_step(Step::VerifyOldCode,
                             tr("验证码已发送到当前邮箱，请输入后继续。"));
                });
        connect(account_client_, &falcon::desktop::AccountClient::email_change_new_code_requested, this,
                [this]() {
                    set_step(Step::VerifyNewCode,
                             tr("当前邮箱验证通过，验证码已发送到新邮箱。"));
                });
        connect(account_client_, &falcon::desktop::AccountClient::email_changed, this,
                [this](const falcon::desktop::AccountIdentity&) { accept(); });
        connect(account_client_, &falcon::desktop::AccountClient::signed_out, this,
                [this]() {
                    set_step(Step::RequestOldCode,
                             tr("账号会话已失效，请重新登录后重试。"));
                });
        connect(account_client_, &falcon::desktop::AccountClient::email_change_failed, this,
                [this](const QString& code, const QString& message) {
                    if (step_ == Step::Submitting) {
                        set_step(submitted_from_);
                    }
                    status_label_->setText(
                        tr("更换失败：%1%2")
                            .arg(code.isEmpty() ? QString() : code + QStringLiteral("："),
                                 message));
                });
    }
}

void ChangeEmailDialog::advance()
{
    if (account_client_ == nullptr || !account_client_->is_signed_in()) {
        status_label_->setText(tr("账号会话已失效，请重新登录后重试。"));
        return;
    }
    switch (step_) {
    case Step::RequestOldCode: {
        const QString email = new_email_edit_->text().trimmed();
        if (!email.contains(QLatin1Char('@')) || !email.contains(QLatin1Char('.'))) {
            status_label_->setText(tr("请输入有效的新邮箱地址。"));
            return;
        }
        step_ = Step::Submitting;
        submitted_from_ = Step::RequestOldCode;
        set_step(Step::Submitting, tr("正在向当前邮箱发送验证码…"));
        account_client_->request_email_change(email);
        return;
    }
    case Step::VerifyOldCode:
        if (old_code_edit_->text().trimmed().isEmpty()) {
            status_label_->setText(tr("请输入当前邮箱收到的验证码。"));
            return;
        }
        step_ = Step::Submitting;
        submitted_from_ = Step::VerifyOldCode;
        set_step(Step::Submitting, tr("正在验证当前邮箱…"));
        account_client_->confirm_email_change(old_code_edit_->text().trimmed(), QString());
        return;
    case Step::VerifyNewCode:
        if (new_code_edit_->text().trimmed().isEmpty()) {
            status_label_->setText(tr("请输入新邮箱收到的验证码。"));
            return;
        }
        step_ = Step::Submitting;
        submitted_from_ = Step::VerifyNewCode;
        set_step(Step::Submitting, tr("正在确认新邮箱…"));
        account_client_->confirm_email_change(old_code_edit_->text().trimmed(),
                                              new_code_edit_->text().trimmed());
        return;
    case Step::Submitting:
        return;
    }
}

void ChangeEmailDialog::set_step(Step step, const QString& message)
{
    step_ = step;
    new_email_edit_->setEnabled(step == Step::RequestOldCode);
    old_code_edit_->setEnabled(step == Step::VerifyOldCode
                               || step == Step::VerifyNewCode);
    new_code_edit_->setEnabled(step == Step::VerifyNewCode);
    advance_button_->setEnabled(step != Step::Submitting);
    switch (step) {
    case Step::RequestOldCode:
        advance_button_->setText(tr("发送当前邮箱验证码"));
        break;
    case Step::VerifyOldCode:
        advance_button_->setText(tr("验证当前邮箱"));
        break;
    case Step::VerifyNewCode:
        advance_button_->setText(tr("确认更换邮箱"));
        break;
    case Step::Submitting:
        advance_button_->setText(tr("正在验证…"));
        break;
    }
    if (!message.isEmpty()) {
        status_label_->setText(message);
    }
}

} // namespace falcon::desktop::proto
