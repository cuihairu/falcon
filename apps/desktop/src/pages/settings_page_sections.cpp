/**
 * @file settings_page_sections.cpp
 * @brief Settings page section builders
 * @author Falcon Team
 * @date 2025-12-28
 */

#include "settings_page.hpp"

#include "../services/extraction_service.hpp"
#include "../services/update_checker.hpp"
#include "../utils/theme_manager.hpp"
#include "../widgets/ui_components.hpp"

#include <QButtonGroup>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QValidator>
#include <QVBoxLayout>

namespace falcon::desktop {
namespace {

class ThemeSwatch final : public QPushButton {
public:
    ThemeSwatch(QColor color, QWidget* parent) : QPushButton(parent), color_(color)
    {
        setFixedSize(28, 28);
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        const QPoint center(14, 14);
        if (isChecked() || hasFocus()) {
            p.setBrush(palette().color(isChecked() ? QPalette::Text : QPalette::Highlight));
            p.drawEllipse(center, 14, 14);
            p.setBrush(palette().color(QPalette::Base));
            p.drawEllipse(center, 12, 12);
        }
        p.setBrush(color_);
        const int radius = underMouse() && !isChecked() ? 11 : 10;
        p.drawEllipse(center, radius, radius);
    }

private:
    QColor color_;
};


/** Stores the speed limit in KB/s while displaying MB/s for larger values. */
class SpeedLimitSpinBox final : public QSpinBox
{
public:
    explicit SpeedLimitSpinBox(QWidget* parent = nullptr)
        : QSpinBox(parent)
    {
        setRange(0, 100000);
        setSpecialValueText(tr("不限速"));
    }

protected:
    void stepBy(int steps) override
    {
        const qint64 step = value() >= 1024 ? 10 : 1;
        const qint64 next = static_cast<qint64>(value()) + step * steps;
        const qint64 bounded = qBound<qint64>(static_cast<qint64>(minimum()),
                                               next,
                                               static_cast<qint64>(maximum()));
        setValue(static_cast<int>(bounded));
    }

    QString textFromValue(int value) const override
    {
        if (value >= 1024) {
            return locale().toString(static_cast<double>(value) / 1024.0,
                                     'f', 2) + QStringLiteral(" MB/s");
        }
        return locale().toString(value) + QStringLiteral(" KB/s");
    }

    int valueFromText(const QString& text) const override
    {
        QString number = text.trimmed();
        bool megabytes = false;
        if (number.endsWith(QStringLiteral("MB/s"), Qt::CaseInsensitive)) {
            megabytes = true;
            number.chop(4);
        } else if (number.endsWith(QStringLiteral("KB/s"), Qt::CaseInsensitive)) {
            number.chop(4);
        } else {
            // When the user replaces the number in an MB/s display, keep the
            // displayed unit even if the selected text omitted its suffix.
            megabytes = value() >= 1024;
        }

        bool ok = false;
        const double amount = locale().toDouble(number.trimmed(), &ok);
        if (!ok || amount <= 0.0) {
            return 0;
        }
        const double kbPerSecond = megabytes ? amount * 1024.0 : amount;
        if (kbPerSecond >= maximum()) {
            return maximum();
        }
        return qBound(minimum(), qRound(kbPerSecond), maximum());
    }

    QValidator::State validate(QString& input, int& position) const override
    {
        Q_UNUSED(position);
        const QString candidate = input.trimmed();
        if (candidate.isEmpty() || candidate == QStringLiteral("+") ||
            candidate == QStringLiteral(".")) {
            return QValidator::Intermediate;
        }

        QString number = candidate;
        if (number.endsWith(QStringLiteral("MB/s"), Qt::CaseInsensitive) ||
            number.endsWith(QStringLiteral("KB/s"), Qt::CaseInsensitive)) {
            number.chop(4);
        }
        bool ok = false;
        const double parsed = locale().toDouble(number.trimmed(), &ok);
        if (ok && parsed >= 0.0) {
            return QValidator::Acceptable;
        }
        return QValidator::Intermediate;
    }
};

} // namespace

QWidget* SettingsPage::create_general_section_widget()
{
    // 对齐 ui-next「常规」分组：启动时打开 / 关闭时最小化到托盘 / 此电脑入口。
    auto* group = new QGroupBox(tr("常规"), this);

    auto* layout = new QVBoxLayout(group);
    layout->setSpacing(16);
    layout->setContentsMargins(16, 8, 16, 16);

    // 启动时打开（0=下载任务，1=上次页面）
    auto* startup_row = new QHBoxLayout();
    auto* startup_text = new QVBoxLayout();
    startup_text->setSpacing(3);
    startup_text->addWidget(new QLabel(tr("启动时打开"), this));
    startup_row->addLayout(startup_text, 1);
    startup_page_combo_ = new QComboBox(this);
    startup_page_combo_->addItem(tr("下载任务"));
    startup_page_combo_->addItem(tr("上次页面"));
    startup_page_combo_->setAccessibleName(tr("启动页面"));
    startup_row->addWidget(startup_page_combo_);
    layout->addLayout(startup_row);

    // 关闭时最小化到托盘（默认开）
    auto* tray_row = new QHBoxLayout();
    auto* tray_text = new QVBoxLayout();
    tray_text->setSpacing(3);
    tray_text->addWidget(new QLabel(tr("关闭时最小化到托盘"), this));
    tray_row->addLayout(tray_text, 1);
    close_to_tray_checkbox_ = new ui::SwitchButton(this);
    close_to_tray_checkbox_->setAccessibleName(tr("关闭时最小化到托盘"));
    tray_row->addWidget(close_to_tray_checkbox_);
    layout->addLayout(tray_row);

#ifdef Q_OS_WIN
    // 在“此电脑”中显示 Falcon（命名空间扩展，仅 Windows）
    auto* entry_row = new QHBoxLayout();
    auto* entry_text = new QVBoxLayout();
    entry_text->setSpacing(3);
    auto* entry_title = new QLabel(tr("在“此电脑”中显示 Falcon"), this);
    entry_text->addWidget(entry_title);
    auto* entry_hint = new QLabel(tr("仅 Windows · 命名空间扩展"), this);
    entry_hint->setObjectName("cardInfoLabel");
    entry_hint->setWordWrap(true);
    entry_text->addWidget(entry_hint);
    entry_row->addLayout(entry_text, 1);
    file_manager_entry_checkbox_ = new ui::SwitchButton(this);
    file_manager_entry_checkbox_->setAccessibleName(tr("在此电脑中显示 Falcon"));
    entry_row->addWidget(file_manager_entry_checkbox_);
    layout->addLayout(entry_row);
    connect(file_manager_entry_checkbox_, &QCheckBox::toggled, this,
            [this](bool checked) { emit file_manager_entry_toggled(checked); });
#endif

    // 初始恢复（自持久化键空间 general/*；阻断信号避免恢复即回写）
    {
        const QSettings settings;
        const QSignalBlocker block_combo(*startup_page_combo_);
        const QSignalBlocker block_tray(*close_to_tray_checkbox_);
        startup_page_combo_->setCurrentIndex(
            qBound(0, settings.value(QStringLiteral("general/startup_page"), 0).toInt(),
                   startup_page_combo_->count() - 1));
        close_to_tray_checkbox_->setChecked(
            settings.value(QStringLiteral("general/close_to_tray"), true).toBool());
    }

    connect(startup_page_combo_, &QComboBox::currentIndexChanged, this, [](int index) {
        QSettings settings;
        settings.setValue(QStringLiteral("general/startup_page"), index);
    });
    connect(close_to_tray_checkbox_, &QCheckBox::toggled, this, [](bool checked) {
        QSettings settings;
        settings.setValue(QStringLiteral("general/close_to_tray"), checked);
    });

    return group;
}

QWidget* SettingsPage::create_feature_flags_section_widget()
{
    auto* group = new QGroupBox(tr("功能开关"), this);

    auto* layout = new QVBoxLayout(group);
    layout->setSpacing(16);
    layout->setContentsMargins(16, 8, 16, 16);

    // One row per flag: label plus hint on the left, checkbox on the right,
    // matching the clipboard monitoring row shape.
    auto add_flag_row = [this, layout](const QString& title,
                                       const QString& description) -> QCheckBox* {
        auto* row = new QHBoxLayout();
        auto* text = new QVBoxLayout();
        text->setSpacing(3);
        text->addWidget(new QLabel(title, this));
        auto* hint = new QLabel(description, this);
        hint->setObjectName("cardInfoLabel");
        hint->setWordWrap(true);
        text->addWidget(hint);
        row->addLayout(text, 1);
        auto* check = new ui::SwitchButton(this);
        check->setAccessibleName(title);
        row->addWidget(check);
        layout->addLayout(row);
        return check;
    };

    cross_device_feature_checkbox_ = add_flag_row(
        tr("跨设备与节点"),
        tr("关闭后侧栏不再显示跨设备、NAS 与路由、NAS Web 管理。"));
    cross_device_feature_checkbox_->setChecked(true);
    connect(cross_device_feature_checkbox_, &QCheckBox::toggled, this,
            [this](bool checked) { emit cross_device_feature_toggled(checked); });

    account_feature_checkbox_ = add_flag_row(
        tr("账号与分享"),
        tr("关闭后侧栏不再显示账号、好友、隔空传送、分享组与分享记录。"));
    account_feature_checkbox_->setChecked(true);
    connect(account_feature_checkbox_, &QCheckBox::toggled, this,
            [this](bool checked) { emit account_feature_toggled(checked); });

    return group;
}

QWidget* SettingsPage::create_clipboard_section_widget()
{
    auto* group = new QGroupBox(tr("剪切板监听"), this);

    auto* layout = new QVBoxLayout(group);
    layout->setSpacing(16);
    layout->setContentsMargins(16, 8, 16, 16);

    auto* monitoring_row = new QHBoxLayout();
    auto* monitoring_text = new QVBoxLayout();
    monitoring_text->setSpacing(3);
    monitoring_text->addWidget(new QLabel(tr("自动检测剪切板链接"), this));
    auto* desc_label = new QLabel(tr("自动从剪切板检测下载链接（HTTP、FTP、磁力链等）。"), this);
    desc_label->setWordWrap(true);
    desc_label->setObjectName("cardInfoLabel");
    monitoring_text->addWidget(desc_label);
    monitoring_row->addLayout(monitoring_text, 1);
    clipboard_monitoring_checkbox_ = new ui::SwitchButton(this);
    clipboard_monitoring_checkbox_->setAccessibleName(tr("自动检测剪切板链接"));
    connect(clipboard_monitoring_checkbox_, &QCheckBox::toggled, this,
            [this](bool checked) { emit clipboard_monitoring_toggled(checked); });
    monitoring_row->addWidget(clipboard_monitoring_checkbox_);
    layout->addLayout(monitoring_row);

    auto* delay_layout = new QHBoxLayout();
    delay_layout->addWidget(new QLabel(tr("检测间隔"), this));
    delay_layout->addStretch(1);
    clipboard_delay_spin_ = new QSpinBox(this);
    clipboard_delay_spin_->setRange(500, 10000);
    clipboard_delay_spin_->setValue(1000);
    clipboard_delay_spin_->setSuffix(" ms");
    delay_layout->addWidget(clipboard_delay_spin_);
    auto* delay_hint = new QLabel(tr("（避免重复触发）"), this);
    delay_hint->setObjectName("cardInfoLabel");
    delay_layout->addWidget(delay_hint);
    layout->addLayout(delay_layout);

    return group;
}

QWidget* SettingsPage::create_download_section_widget()
{
    auto* group = new QGroupBox(tr("下载"), this);

    auto* layout = new QFormLayout(group);
    layout->setSpacing(16);
    layout->setContentsMargins(16, 8, 16, 16);
    layout->setLabelAlignment(Qt::AlignRight);

    // Default download directory. The label carries no colon: the prototype
    // row labels have none, and it has no description line that would need
    // one.
    auto* dir_label = new QLabel(tr("默认下载目录"), this);

    auto* dir_layout = new QHBoxLayout();
    dir_layout->setSpacing(8);
    download_dir_edit_ = new QLineEdit(QDir::homePath() + "/Downloads", this);
    download_dir_edit_->setReadOnly(true);
    dir_layout->addWidget(download_dir_edit_, 1);

    // Prototype `.btn.sm`: outlined small button, not the ghost #toolButton.
    auto* browse_btn = new QPushButton(tr("浏览…"), this);
    browse_btn->setCursor(Qt::PointingHandCursor);
    browse_btn->setObjectName("smButton");
    connect(browse_btn, &QPushButton::clicked, this, &SettingsPage::browse_download_dir);
    dir_layout->addWidget(browse_btn);

    layout->addRow(dir_label, dir_layout);

    // Maximum concurrent downloads
    auto* max_label = new QLabel(tr("最大并发下载数"), this);
    auto* max_layout = new QHBoxLayout();
    max_layout->setSpacing(8);

    max_downloads_spin_ = new QSpinBox(this);
    max_downloads_spin_->setRange(1, 10);
    max_downloads_spin_->setValue(3);
    max_layout->addWidget(max_downloads_spin_);
    max_layout->addStretch();

    layout->addRow(max_label, max_layout);

    return group;
}

QWidget* SettingsPage::create_speed_limit_section_widget()
{
    auto* group = new QGroupBox(tr("限速"), this);

    auto* layout = new QFormLayout(group);
    layout->setSpacing(16);
    layout->setContentsMargins(16, 8, 16, 16);
    layout->setLabelAlignment(Qt::AlignRight);

    // Task speed limit
    auto* task_limit_label = new QLabel(tr("单任务限速"), this);
    auto* task_limit_layout = new QHBoxLayout();
    task_limit_layout->setSpacing(8);

    task_speed_limit_spin_ = new SpeedLimitSpinBox(this);
    task_speed_limit_spin_->setObjectName("taskSpeedLimitSpin");
    task_speed_limit_spin_->setValue(0);
    task_limit_layout->addWidget(task_speed_limit_spin_);

    auto* task_limit_hint = new QLabel(tr("（0 = 不限速）"), this);
    task_limit_hint->setObjectName("cardInfoLabel");
    task_limit_layout->addWidget(task_limit_hint);
    task_limit_layout->addStretch();

    layout->addRow(task_limit_label, task_limit_layout);

    // Global speed limit
    auto* global_limit_label = new QLabel(tr("全局限速"), this);
    auto* global_limit_layout = new QHBoxLayout();
    global_limit_layout->setSpacing(8);

    global_speed_limit_spin_ = new SpeedLimitSpinBox(this);
    global_speed_limit_spin_->setObjectName("globalSpeedLimitSpin");
    global_speed_limit_spin_->setValue(0);
    global_limit_layout->addWidget(global_speed_limit_spin_);

    auto* global_limit_hint = new QLabel(tr("（0 = 不限速）"), this);
    global_limit_hint->setObjectName("cardInfoLabel");
    global_limit_layout->addWidget(global_limit_hint);
    global_limit_layout->addStretch();

    layout->addRow(global_limit_label, global_limit_layout);

    auto* upload_limit_label = new QLabel(tr("全局上传限速"), this);
    auto* upload_limit_layout = new QHBoxLayout();
    upload_limit_layout->setSpacing(8);
    global_upload_speed_limit_spin_ = new SpeedLimitSpinBox(this);
    global_upload_speed_limit_spin_->setObjectName("globalUploadSpeedLimitSpin");
    global_upload_speed_limit_spin_->setValue(0);
    upload_limit_layout->addWidget(global_upload_speed_limit_spin_);
    auto* upload_limit_hint = new QLabel(tr("（BT/P2P 上传，0 = 不限速）"), this);
    upload_limit_hint->setObjectName("cardInfoLabel");
    upload_limit_layout->addWidget(upload_limit_hint);
    upload_limit_layout->addStretch();
    layout->addRow(upload_limit_label, upload_limit_layout);

    // 说明文字
    auto* desc_label = new QLabel(
        tr("限速有助于控制带宽占用；全局限速对所有下载任务生效。"),
        this
    );
    desc_label->setWordWrap(true);
    desc_label->setObjectName("cardInfoLabel");
    layout->addRow("", desc_label);

    return group;
}

QWidget* SettingsPage::create_seeding_section_widget()
{
    auto* group = new QGroupBox(tr("做种（BitTorrent）"), this);

    auto* layout = new QFormLayout(group);
    layout->setSpacing(16);
    layout->setContentsMargins(16, 8, 16, 16);
    layout->setLabelAlignment(Qt::AlignRight);

    // seed-ratio 默认值
    auto* ratio_label = new QLabel(tr("做种份额比"), this);
    auto* ratio_layout = new QHBoxLayout();
    ratio_layout->setSpacing(8);

    seed_ratio_spin_ = new QDoubleSpinBox(this);
    seed_ratio_spin_->setRange(0.0, 999.0);
    seed_ratio_spin_->setSingleStep(0.05);
    seed_ratio_spin_->setDecimals(2);
    seed_ratio_spin_->setValue(1.0);
    ratio_layout->addWidget(seed_ratio_spin_);

    auto* ratio_hint = new QLabel(tr("（0 = 不按份额停止）"), this);
    ratio_hint->setObjectName("cardInfoLabel");
    ratio_layout->addWidget(ratio_hint);
    ratio_layout->addStretch();

    layout->addRow(ratio_label, ratio_layout);

    // seed-time 默认值（分钟）
    auto* time_label = new QLabel(tr("做种时长"), this);
    auto* time_layout = new QHBoxLayout();
    time_layout->setSpacing(8);

    seed_time_spin_ = new QSpinBox(this);
    seed_time_spin_->setRange(0, 525600);
    seed_time_spin_->setValue(0);
    seed_time_spin_->setSuffix(tr(" 分钟"));
    seed_time_spin_->setSpecialValueText(tr("不限时"));
    time_layout->addWidget(seed_time_spin_);

    auto* time_hint = new QLabel(tr("（0 = 不限时，仅按份额比停止）"), this);
    time_hint->setObjectName("cardInfoLabel");
    time_layout->addWidget(time_hint);
    time_layout->addStretch();

    layout->addRow(time_label, time_layout);

    // 说明文字
    auto* desc_label = new QLabel(
        tr("做种默认值对新 BitTorrent 任务生效；满足任一条件（份额比或时长）即停止做种。"),
        this
    );
    desc_label->setWordWrap(true);
    desc_label->setObjectName("cardInfoLabel");
    layout->addRow("", desc_label);

    return group;
}

QWidget* SettingsPage::create_trash_section_widget()
{
    auto* group = new QGroupBox(tr("回收站"), this);

    auto* layout = new QFormLayout(group);
    layout->setSpacing(16);
    layout->setContentsMargins(16, 8, 16, 16);
    layout->setLabelAlignment(Qt::AlignRight);

    // 保留天数
    auto* days_label = new QLabel(tr("文件保留"), this);
    auto* days_layout = new QHBoxLayout();
    days_layout->setSpacing(8);

    trash_retention_spin_ = new QSpinBox(this);
    trash_retention_spin_->setRange(0, 365);
    trash_retention_spin_->setValue(7);
    trash_retention_spin_->setSuffix(tr(" 天"));
    trash_retention_spin_->setSpecialValueText(tr("不自动清理"));
    days_layout->addWidget(trash_retention_spin_);

    auto* days_hint = new QLabel(tr("（0 = 不自动清理，仅手动清空）"), this);
    days_hint->setObjectName("cardInfoLabel");
    days_layout->addWidget(days_hint);
    days_layout->addStretch();

    layout->addRow(days_label, days_layout);

    // 说明文字
    auto* desc_label = new QLabel(
        tr("删除任务时，成品文件移入下载目录的 .falcon-trash 暂存；超过保留天数后启动时自动清理，期间可随时恢复。"),
        this
    );
    desc_label->setWordWrap(true);
    desc_label->setObjectName("cardInfoLabel");
    layout->addRow("", desc_label);

    return group;
}

QWidget* SettingsPage::create_completion_action_section_widget()
{
    auto* group = new QGroupBox(tr("下载完成后"), this);

    auto* layout = new QVBoxLayout(group);
    layout->setSpacing(16);
    layout->setContentsMargins(16, 8, 16, 16);

    // Action selection
    auto* action_layout = new QHBoxLayout();
    action_layout->setSpacing(12);

    auto* action_label = new QLabel(tr("完成后动作"), this);
    action_layout->addWidget(action_label);

    completion_action_combo_ = new QComboBox(this);
    completion_action_combo_->addItem(tr("无操作"));
    completion_action_combo_->addItem(tr("打开文件"));
    completion_action_combo_->addItem(tr("打开文件夹"));
    completion_action_combo_->addItem(tr("仅显示通知"));
    action_layout->addWidget(completion_action_combo_);

    action_layout->addStretch();
    layout->addLayout(action_layout);

    // B18: 已完成任务双击行为（默认打开文件，可切换为打开所在文件夹）
    auto* dbl_layout = new QHBoxLayout();
    dbl_layout->setSpacing(12);

    auto* dbl_label = new QLabel(tr("已完成双击"), this);
    dbl_layout->addWidget(dbl_label);

    completed_double_click_combo_ = new QComboBox(this);
    completed_double_click_combo_->addItem(tr("打开文件（默认）"));
    completed_double_click_combo_->addItem(tr("打开所在文件夹"));
    dbl_layout->addWidget(completed_double_click_combo_);

    dbl_layout->addStretch();
    layout->addLayout(dbl_layout);

    // 说明文字
    auto* desc_label = new QLabel(
        tr("选择下载完成后的动作；多文件任务仅显示通知。「已完成双击」决定在下载页双击已完成任务时打开文件还是所在文件夹，改动立即生效。"),
        this
    );
    desc_label->setWordWrap(true);
    desc_label->setObjectName("cardInfoLabel");
    layout->addWidget(desc_label);

    // 自动解压全局开关（todo F-DL-EXTRACT，默认关）：勾选后压缩包成品
    // 下载完成即自动解压；单任务可在下载页右键「自动解压」覆盖（总是/
    // 从不）。持久化与语义判定都在 ExtractionService（键 extraction/），
    // 页面即时写入，无需另存 desktop 组键
    auto_extract_checkbox_ = new ui::SwitchButton(tr("压缩包下载完成后自动解压（默认关）"), this);
    auto_extract_checkbox_->setChecked(
        ExtractionService::auto_extract_enabled());
    layout->addWidget(auto_extract_checkbox_);
    connect(auto_extract_checkbox_, &QCheckBox::toggled, this,
            [](bool on) { ExtractionService::set_auto_extract_enabled(on); });

    // B18: 双击行为变更即时上抛（MainWindow 落 QSettings；下载页双击时
    // 即时读取，无需向下载页回写）
    connect(completed_double_click_combo_, &QComboBox::currentIndexChanged,
            this, [this](int index) { emit completed_double_click_changed(index); });

    return group;
}

QWidget* SettingsPage::create_connection_section_widget()
{
    auto* group = new QGroupBox(tr("连接"), this);

    auto* layout = new QFormLayout(group);
    layout->setSpacing(16);
    layout->setContentsMargins(16, 8, 16, 16);
    layout->setLabelAlignment(Qt::AlignRight);

    // Default connections
    auto* conn_label = new QLabel(tr("默认连接数"), this);
    default_connections_spin_ = new QSpinBox(this);
    default_connections_spin_->setRange(1, 16);
    default_connections_spin_->setValue(4);
    layout->addRow(conn_label, default_connections_spin_);

    // Connection timeout
    auto* timeout_label = new QLabel(tr("连接超时"), this);
    connection_timeout_spin_ = new QSpinBox(this);
    connection_timeout_spin_->setRange(5, 120);
    connection_timeout_spin_->setValue(30);
    connection_timeout_spin_->setSuffix(" s");
    layout->addRow(timeout_label, connection_timeout_spin_);

    // Retry count
    auto* retry_label = new QLabel(tr("重试次数"), this);
    retry_count_spin_ = new QSpinBox(this);
    retry_count_spin_->setRange(0, 10);
    retry_count_spin_->setValue(3);
    layout->addRow(retry_label, retry_count_spin_);

    // Daemon RPC 模式：经 Falcon JSON-RPC 连接 falcon-daemon。
    // 后端在应用启动时创建，切换需重启应用生效。
    auto* daemon_label = new QLabel(tr("Daemon 模式"), this);
    daemon_enabled_checkbox_ = new ui::SwitchButton(
        tr("连接 falcon-daemon（重启后生效）"), this);
    layout->addRow(daemon_label, daemon_enabled_checkbox_);

    auto* daemon_url_label = new QLabel(tr("Daemon RPC URL"), this);
    daemon_url_edit_ = new QLineEdit(this);
    daemon_url_edit_->setPlaceholderText("http://127.0.0.1:6800/jsonrpc");
    layout->addRow(daemon_url_label, daemon_url_edit_);

    auto* daemon_secret_label = new QLabel(tr("Daemon RPC 密钥"), this);
    daemon_secret_edit_ = new QLineEdit(this);
    daemon_secret_edit_->setEchoMode(QLineEdit::Password);
    daemon_secret_edit_->setPlaceholderText(tr("token 密钥（可选）"));
    layout->addRow(daemon_secret_label, daemon_secret_edit_);

    // ---- 全局代理（ui-next：不使用 / 系统代理 / 手动配置） ----
    // 硬规则：局域网发现与 daemon RPC 始终直连；UDP tracker / DHT 不走
    // HTTP 代理，BT 代理需 SOCKS5。应用层代理由 MainWindow 立即重建。
    const auto persist_proxy = [this] {
        QSettings settings;
        settings.setValue(QStringLiteral("proxy/mode"), proxy_mode_combo_->currentIndex());
        settings.setValue(QStringLiteral("proxy/type"), proxy_type_combo_->currentIndex());
        settings.setValue(QStringLiteral("proxy/host"), proxy_host_edit_->text().trimmed());
        settings.setValue(QStringLiteral("proxy/port"), proxy_port_spin_->value());
        settings.setValue(QStringLiteral("proxy/user"), proxy_user_edit_->text().trimmed());
        settings.setValue(QStringLiteral("proxy/password"), proxy_password_edit_->text());
        emit proxy_settings_changed();
    };

    proxy_mode_combo_ = new QComboBox(this);
    proxy_mode_combo_->addItem(tr("不使用"));
    proxy_mode_combo_->addItem(tr("系统代理"));
    proxy_mode_combo_->addItem(tr("手动配置"));
    layout->addRow(new QLabel(tr("全局代理"), this), proxy_mode_combo_);

    proxy_type_combo_ = new QComboBox(this);
    proxy_type_combo_->addItem(QStringLiteral("HTTP"));
    proxy_type_combo_->addItem(QStringLiteral("SOCKS5"));
    layout->addRow(new QLabel(tr("代理类型"), this), proxy_type_combo_);

    auto* addr_row = new QHBoxLayout;
    proxy_host_edit_ = new QLineEdit(this);
    proxy_host_edit_->setPlaceholderText(tr("主机，如 127.0.0.1"));
    addr_row->addWidget(proxy_host_edit_, 1);
    proxy_port_spin_ = new QSpinBox(this);
    proxy_port_spin_->setRange(0, 65535);
    proxy_port_spin_->setSpecialValueText(tr("端口"));
    proxy_port_spin_->setMaximumWidth(110);
    addr_row->addWidget(proxy_port_spin_);
    layout->addRow(new QLabel(tr("代理地址"), this), addr_row);

    auto* auth_row = new QHBoxLayout;
    proxy_user_edit_ = new QLineEdit(this);
    proxy_user_edit_->setPlaceholderText(tr("用户名（可选）"));
    auth_row->addWidget(proxy_user_edit_, 1);
    proxy_password_edit_ = new QLineEdit(this);
    proxy_password_edit_->setEchoMode(QLineEdit::Password);
    proxy_password_edit_->setPlaceholderText(tr("密码（可选）"));
    auth_row->addWidget(proxy_password_edit_, 1);
    layout->addRow(new QLabel(tr("代理认证"), this), auth_row);

    // 初始恢复（自持久化键空间 proxy/*；阻断信号避免恢复即回写）
    {
        const QSettings settings;
        const QSignalBlocker block(*proxy_mode_combo_);
        proxy_mode_combo_->setCurrentIndex(
            qBound(0, settings.value(QStringLiteral("proxy/mode"), 0).toInt(),
                   proxy_mode_combo_->count() - 1));
        proxy_type_combo_->setCurrentIndex(
            qBound(0, settings.value(QStringLiteral("proxy/type"), 0).toInt(),
                   proxy_type_combo_->count() - 1));
        proxy_host_edit_->setText(
            settings.value(QStringLiteral("proxy/host")).toString());
        proxy_port_spin_->setValue(
            settings.value(QStringLiteral("proxy/port"), 7890).toInt());
        proxy_user_edit_->setText(
            settings.value(QStringLiteral("proxy/user")).toString());
        proxy_password_edit_->setText(
            settings.value(QStringLiteral("proxy/password")).toString());
    }

    // 初始可见性：手动配置时才展开类型/地址/认证行
    const auto sync_proxy_fields = [this] {
        const bool manual = proxy_mode_combo_->currentIndex() == 2;
        proxy_type_combo_->setEnabled(manual);
        proxy_host_edit_->setEnabled(manual);
        proxy_port_spin_->setEnabled(manual);
        proxy_user_edit_->setEnabled(manual);
        proxy_password_edit_->setEnabled(manual);
    };
    sync_proxy_fields();
    connect(proxy_mode_combo_, &QComboBox::currentIndexChanged, this,
            [this, sync_proxy_fields, persist_proxy](int) {
                sync_proxy_fields();
                persist_proxy();
            });
    connect(proxy_type_combo_, &QComboBox::currentIndexChanged, this,
            [persist_proxy](int) { persist_proxy(); });
    connect(proxy_host_edit_, &QLineEdit::editingFinished, this, persist_proxy);
    connect(proxy_port_spin_, &QSpinBox::editingFinished, this, persist_proxy);
    connect(proxy_user_edit_, &QLineEdit::editingFinished, this, persist_proxy);
    connect(proxy_password_edit_, &QLineEdit::editingFinished, this, persist_proxy);

    return group;
}

QWidget* SettingsPage::create_notification_section_widget()
{
    auto* group = new QGroupBox(tr("通知"), this);

    auto* layout = new QVBoxLayout(group);
    layout->setSpacing(16);
    layout->setContentsMargins(16, 8, 16, 16);

    notifications_checkbox_ = new ui::SwitchButton(tr("启用通知"), this);
    notifications_checkbox_->setChecked(true);
    layout->addWidget(notifications_checkbox_);

    sound_notification_checkbox_ = new ui::SwitchButton(tr("提示音"), this);
    layout->addWidget(sound_notification_checkbox_);

    // ui-next 通知组补充项（即时生效、自持久化 + 初始恢复）
    const QSettings notify_settings;
    notify_error_checkbox_ = new ui::SwitchButton(tr("错误提醒"), this);
    notify_error_checkbox_->setChecked(
        notify_settings.value(QStringLiteral("notify_error_enabled"), true).toBool());
    connect(notify_error_checkbox_, &QCheckBox::toggled, this, [](bool on) {
        QSettings().setValue(QStringLiteral("notify_error_enabled"), on);
    });
    layout->addWidget(notify_error_checkbox_);

    // 两层模型互斥规则：前台 → 仅应用内 toast；后台/托盘 → 系统通知
    notify_foreground_inapp_checkbox_ = new ui::SwitchButton(
        tr("前台时仅应用内提醒（不弹系统通知）"), this);
    notify_foreground_inapp_checkbox_->setChecked(
        notify_settings.value(QStringLiteral("notify_foreground_inapp"), true).toBool());
    connect(notify_foreground_inapp_checkbox_, &QCheckBox::toggled, this, [](bool on) {
        QSettings().setValue(QStringLiteral("notify_foreground_inapp"), on);
    });
    layout->addWidget(notify_foreground_inapp_checkbox_);

    auto* note = new QLabel(
        tr("应用在前台不打扰；后台或最小化到托盘时走系统通知"
           "（Windows 右下角 / macOS 通知中心 / Linux 由桌面环境决定）。"), this);
    note->setObjectName("summaryCaption");
    note->setWordWrap(true);
    layout->addWidget(note);

    return group;
}

QWidget* SettingsPage::create_float_widget_section_widget()
{
    auto* group = new QGroupBox(tr("悬浮速度窗"), this);

    auto* layout = new QVBoxLayout(group);
    layout->setSpacing(16);
    layout->setContentsMargins(16, 8, 16, 16);

    // ui-next 同款分段选择器（与外观组 viewSegmented 同样式）：隐藏 combo
    // 作数据模型（既有存取面/信号/持久化不变），分段按钮驱动它
    const auto make_segments = [this](QButtonGroup*& buttons, QComboBox* model,
                                      const QStringList& labels) {
        auto* container = new QWidget(this);
        container->setObjectName("viewSegmented");
        // 同外观组：普通 QWidget 必须 WA_StyledBackground 才绘制底纹
        container->setAttribute(Qt::WA_StyledBackground, true);
        auto* box = new QHBoxLayout(container);
        box->setContentsMargins(3, 3, 3, 3);
        box->setSpacing(0);
        buttons = new QButtonGroup(container);
        for (int i = 0; i < labels.size(); ++i) {
            auto* button = new QPushButton(labels.at(i), container);
            button->setObjectName("viewSegmentButton");
            button->setCheckable(true);
            button->setCursor(Qt::PointingHandCursor);
            buttons->addButton(button, i);
            box->addWidget(button);
            connect(button, &QPushButton::clicked, this,
                    [model, i]() { model->setCurrentIndex(i); });
        }
        // combo → 分段按钮回同步（程序化 setter / 启动恢复）
        connect(model, &QComboBox::currentIndexChanged, container,
                [buttons](int index) {
                    if (auto* b = buttons->button(index)) b->setChecked(true);
                });
        buttons->button(model->currentIndex() >= 0 ? model->currentIndex() : 0)
            ->setChecked(true);
        return container;
    };

    // ui-next 三态显示策略（替代单一开关）：永久关闭 / 总显示 / 仅下载时显示。
    // 默认值「总显示」；float_enabled_checkbox_ 语义由策略映射（policy != 0）
    float_policy_combo_ = new QComboBox(this);
    float_policy_combo_->addItem(tr("永久关闭"));
    float_policy_combo_->addItem(tr("总显示"));
    float_policy_combo_->addItem(tr("仅下载时显示"));
    // 初始恢复（旧键 desktop/float_widget_enabled 迁移：有布尔记录且无
    // 三态记录时映射 true→总显示 / false→永久关闭）
    {
        const QSettings settings;
        int policy = 1;
        if (settings.contains(QStringLiteral("float_policy"))) {
            policy = settings.value(QStringLiteral("float_policy"), 1).toInt();
        } else {
            policy = settings.value(
                         QStringLiteral("desktop/float_widget_enabled"), true)
                         .toBool()
                         ? 1
                         : 0;
        }
        const QSignalBlocker block(*float_policy_combo_);
        float_policy_combo_->setCurrentIndex(qBound(0, policy, 2));
    }
    connect(float_policy_combo_, &QComboBox::currentIndexChanged, this,
            [this](int index) {
                QSettings().setValue(QStringLiteral("float_policy"), index);
                emit float_widget_toggled(index != 0);
                emit float_policy_changed(index);
            });
    auto* policy_row = new QHBoxLayout();
    policy_row->addWidget(new QLabel(tr("显示策略"), this));
    policy_row->addWidget(make_segments(float_policy_buttons_, float_policy_combo_,
                                        {tr("永久关闭"), tr("总显示"),
                                         tr("仅下载时显示")}));
    policy_row->addStretch();
    layout->addLayout(policy_row);

    // 兼容旧 API：bool 语义 = 策略非「永久关闭」（不独立显示勾选框）
    float_enabled_checkbox_ = new ui::SwitchButton(
        tr("显示悬浮速度窗（始终置顶，可拖动到任意位置）"), this);
    float_enabled_checkbox_->setChecked(true);
    float_enabled_checkbox_->setVisible(false);
    connect(float_enabled_checkbox_, &QCheckBox::toggled, this,
            [this](bool checked) {
                if (float_policy_combo_) {
                    const QSignalBlocker block(*float_policy_combo_);
                    float_policy_combo_->setCurrentIndex(checked ? 1 : 0);
                }
            });

    // ui-next 形态分段（六边形紧凑 / 长方形详情），combo 作数据模型
    float_shape_combo_ = new QComboBox(this);
    float_shape_combo_->addItem(tr("六边形紧凑"));
    float_shape_combo_->addItem(tr("长方形详情"));
    float_shape_combo_->setCurrentIndex(0);
    connect(float_shape_combo_, &QComboBox::currentIndexChanged, this,
            [this](int index) { emit float_shape_changed(index == 0); });
    auto* shape_row = new QHBoxLayout();
    shape_row->addWidget(new QLabel(tr("形态"), this));
    shape_row->addWidget(make_segments(float_shape_buttons_, float_shape_combo_,
                                       {tr("六边形紧凑"), tr("长方形详情")}));
    shape_row->addStretch();
    layout->addLayout(shape_row);

    // ui-next：悬停任务明细（胶囊下方弹出每个下载中任务的进度/速度/进度条）
    float_hover_detail_checkbox_ = new ui::SwitchButton(
        tr("悬停显示任务明细"), this);
    float_hover_detail_checkbox_->setChecked(
        QSettings().value(QStringLiteral("float_hover_detail"), true).toBool());
    connect(float_hover_detail_checkbox_, &QCheckBox::toggled, this, [](bool on) {
        QSettings().setValue(QStringLiteral("float_hover_detail"), on);
    });
    layout->addWidget(float_hover_detail_checkbox_);

    // ui-next：拖到屏幕边缘自动收缩为窄条胶囊，悬停/点击展开
    float_edge_dock_checkbox_ = new ui::SwitchButton(tr("贴边自动收起"), this);
    float_edge_dock_checkbox_->setChecked(
        QSettings().value(QStringLiteral("float_edge_dock"), true).toBool());
    connect(float_edge_dock_checkbox_, &QCheckBox::toggled, this, [](bool on) {
        QSettings().setValue(QStringLiteral("float_edge_dock"), on);
    });
    layout->addWidget(float_edge_dock_checkbox_);

    auto* note = new QLabel(
        tr("显示策略与托盘菜单联动；仅下载时显示 = 无下载中任务自动隐藏，新任务开始自动出现。"
           "贴边后收缩为窄条胶囊，悬停或点击展开回完整形态。"), this);
    note->setObjectName("summaryCaption");
    note->setWordWrap(true);
    layout->addWidget(note);

    // ---- 以下为 Qt 扩展项（原型之外，见 qt-parity.zh.md「Qt 超前于原型」） ----
    auto* extras = new QLabel(tr("扩展项"), this);
    extras->setObjectName("sectionLabel");
    layout->addWidget(extras);

    float_show_active_checkbox_ = new ui::SwitchButton(tr("显示活跃任务数"), this);
    float_show_active_checkbox_->setChecked(true);
    layout->addWidget(float_show_active_checkbox_);

    float_show_progress_checkbox_ = new ui::SwitchButton(tr("显示总进度"), this);
    float_show_progress_checkbox_->setChecked(true);
    layout->addWidget(float_show_progress_checkbox_);

    auto* size_row = new QHBoxLayout();
    size_row->addWidget(new QLabel(tr("大小"), this));
    float_size_combo_ = new QComboBox(this);
    float_size_combo_->addItem(tr("小"));
    float_size_combo_->addItem(tr("中"));
    float_size_combo_->addItem(tr("大"));
    float_size_combo_->setCurrentIndex(0); // B21①: 默认紧密档 = 小
    size_row->addWidget(float_size_combo_);
    size_row->addStretch();
    layout->addLayout(size_row);

    auto* opacity_row = new QHBoxLayout();
    opacity_row->addWidget(new QLabel(tr("透明度"), this));
    float_opacity_spin_ = new QSpinBox(this);
    float_opacity_spin_->setRange(30, 100);
    float_opacity_spin_->setSuffix(tr(" %"));
    float_opacity_spin_->setValue(90);
    opacity_row->addWidget(float_opacity_spin_);
    opacity_row->addStretch();
    layout->addLayout(opacity_row);

    float_click_through_checkbox_ = new ui::SwitchButton(
        tr("鼠标穿透（开启后点击会穿过悬浮窗，需回到此处关闭）"), this);
    layout->addWidget(float_click_through_checkbox_);

    return group;
}

QWidget* SettingsPage::create_about_section_widget()
{
    auto* group = new QGroupBox(tr("关于与更新"), this);

    auto* layout = new QVBoxLayout(group);
    layout->setSpacing(16);
    layout->setContentsMargins(16, 8, 16, 16);

    // 版本行：当前版本 + 检查按钮
    auto* version_layout = new QHBoxLayout();
    version_layout->setSpacing(12);

    version_layout->addWidget(new QLabel(tr("当前版本"), this));

    auto* version_label = new QLabel(UpdateChecker::current_version(), this);
    version_layout->addWidget(version_label);

    version_layout->addStretch();

    check_updates_button_ = new QPushButton(tr("检查更新"), this);
    check_updates_button_->setCursor(Qt::PointingHandCursor);
    check_updates_button_->setObjectName("toolButton");
    version_layout->addWidget(check_updates_button_);

    layout->addLayout(version_layout);

    // 检查结果（链接跳 GitHub 发布页——无自更新，aria2 同姿态）
    update_result_label_ = new QLabel(tr("尚未检查更新。"), this);
    update_result_label_->setObjectName("cardInfoLabel");
    update_result_label_->setWordWrap(true);
    update_result_label_->setTextInteractionFlags(Qt::TextBrowserInteraction);
    update_result_label_->setOpenExternalLinks(true);
    layout->addWidget(update_result_label_);

    check_updates_on_startup_checkbox_ = new ui::SwitchButton(tr("自动检查更新"), this);
    check_updates_on_startup_checkbox_->setChecked(true);
    layout->addWidget(check_updates_on_startup_checkbox_);

    auto* update_options = new QHBoxLayout();
    update_options->addWidget(new QLabel(tr("更新渠道"), this));
    update_channel_combo_ = new QComboBox(this);
    update_channel_combo_->addItem(tr("稳定版（Release）"), 0);
    update_channel_combo_->addItem(tr("开发版（每日构建）"), 1);
    update_options->addWidget(update_channel_combo_);
    update_options->addSpacing(16);
    update_options->addWidget(new QLabel(tr("检测周期"), this));
    update_interval_combo_ = new QComboBox(this);
    update_interval_combo_->addItem(tr("每天"), 1);
    update_interval_combo_->addItem(tr("每 3 天"), 3);
    update_interval_combo_->addItem(tr("每 7 天"), 7);
    update_options->addWidget(update_interval_combo_);
    update_options->addStretch();
    layout->addLayout(update_options);

    auto* desc_label = new QLabel(
        tr("发现新版本时提供 GitHub 发布页链接，应用不会自动下载或安装更新。"), this);
    desc_label->setObjectName("cardInfoLabel");
    layout->addWidget(desc_label);

    // 页面内自持一个检查器（MainWindow 另持一个做启动静默检查）
    update_checker_ = new UpdateChecker(this);
    connect(check_updates_button_, &QPushButton::clicked, this, [this]() {
        if (update_checker_->checking()) {
            return;
        }
        check_updates_button_->setEnabled(false);
        check_updates_button_->setText(tr("正在检查…"));
        update_result_label_->setText(tr("正在连接 GitHub Releases…"));
        update_checker_->check_for_updates(
            get_update_channel() == 1 ? UpdateChecker::Channel::Dev
                                      : UpdateChecker::Channel::Stable);
    });
    connect(update_checker_, &UpdateChecker::update_available, this,
            [this](const QString& latest, const QString& url) {
        check_updates_button_->setEnabled(true);
        check_updates_button_->setText(tr("检查更新"));
        update_result_label_->setText(
            tr("发现新版本 %1，可<a href=\"%2\">前往发布页下载</a>。").arg(latest, url));
    });
    connect(update_checker_, &UpdateChecker::up_to_date, this, [this]() {
        check_updates_button_->setEnabled(true);
        check_updates_button_->setText(tr("检查更新"));
        update_result_label_->setText(tr("当前已是最新版本。"));
    });
    connect(update_checker_, &UpdateChecker::check_failed, this,
            [this](const QString& reason) {
        check_updates_button_->setEnabled(true);
        check_updates_button_->setText(tr("检查更新"));
        update_result_label_->setText(tr("检查失败：%1").arg(reason));
    });

    return group;
}

QWidget* SettingsPage::create_appearance_section_widget()
{
    auto* group = new QGroupBox(tr("外观"), this);
    group->setObjectName("appearanceGroup");

    auto* layout = new QVBoxLayout(group);
    layout->setSpacing(0);
    layout->setContentsMargins(16, 8, 16, 16);

    // Keep the existing index-based settings contract while presenting the
    // visual controls specified by the ui-next prototype.
    theme_family_combo_ = new QComboBox(this);
    theme_mode_combo_ = new QComboBox(this);
    task_view_combo_ = new QComboBox(this);
    for (int i = 0; i < theme_family_count; ++i)
        theme_family_combo_->addItem(ThemeManager::family_name(static_cast<ThemeFamily>(i)));
    for (auto mode : {ThemeMode::Light, ThemeMode::Dark, ThemeMode::System})
        theme_mode_combo_->addItem(ThemeManager::mode_name(mode));
    task_view_combo_->addItem(tr("卡片视图（默认）"), true);
    task_view_combo_->addItem(tr("列表视图"), false);
    theme_family_combo_->hide();
    theme_mode_combo_->hide();
    task_view_combo_->hide();

    auto make_row = [this, layout](const QString& title, const QString& description) {
        if (layout->count() > 0) {
            layout->addSpacing(16);
            auto* separator = new QFrame(this);
            separator->setObjectName("settingsRowSeparator");
            separator->setFixedHeight(1);
            layout->addWidget(separator);
            layout->addSpacing(16);
        }
        auto* row = new QHBoxLayout();
        auto* labels = new QVBoxLayout();
        labels->setSpacing(5);
        auto* name = new QLabel(title, this);
        name->setObjectName("settingsRowTitle");
        labels->addWidget(name);
        if (!description.isEmpty()) {
            auto* hint = new QLabel(description, this);
            hint->setObjectName("cardInfoLabel");
            hint->setWordWrap(true);
            labels->addWidget(hint);
        }
        row->addLayout(labels, 1);
        layout->addLayout(row);
        return row;
    };
    auto make_segments = [this](QButtonGroup*& buttons, QComboBox* model,
                                const QStringList& labels) {
        auto* container = new QWidget(this);
        container->setObjectName("viewSegmented");
        // 普通 QWidget 不绘制样式表背景：打开 WA_StyledBackground
        // 才有分段选择器的底纹（input_bg 圆角条）
        container->setAttribute(Qt::WA_StyledBackground, true);
        auto* box = new QHBoxLayout(container);
        box->setContentsMargins(3, 3, 3, 3);
        box->setSpacing(0);
        buttons = new QButtonGroup(container);
        for (int i = 0; i < labels.size(); ++i) {
            auto* button = new QPushButton(labels.at(i), container);
            button->setObjectName("viewSegmentButton");
            button->setCheckable(true);
            button->setCursor(Qt::PointingHandCursor);
            buttons->addButton(button, i);
            box->addWidget(button);
            connect(button, &QPushButton::clicked, this, [model, i]() { model->setCurrentIndex(i); });
        }
        buttons->button(0)->setChecked(true);
        return container;
    };

    auto* family_row = make_row(tr("主题色"), tr("浅色和深色分别适配"));
    auto* swatches = new QWidget(this);
    auto* swatch_layout = new QHBoxLayout(swatches);
    swatch_layout->setContentsMargins(0, 0, 0, 0);
    swatch_layout->setSpacing(0);
    theme_family_buttons_ = new QButtonGroup(swatches);
    constexpr QRgb colors[] = {0xe86529, 0x4789eb, 0x159868, 0x9260ed,
                               0x10aebb, 0xdf4886, 0xefa921};
    static_assert(sizeof(colors) / sizeof(*colors) == theme_family_count);
    for (int i = 0; i < theme_family_count; ++i) {
        auto* button = new ThemeSwatch(QColor::fromRgb(colors[i]), swatches);
        button->setAccessibleName(theme_family_combo_->itemText(i));
        button->setToolTip(theme_family_combo_->itemText(i));
        theme_family_buttons_->addButton(button, i);
        swatch_layout->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, i]() { theme_family_combo_->setCurrentIndex(i); });
    }
    theme_family_buttons_->button(0)->setChecked(true);
    current_theme_family_label_ = new QLabel(tr("暖橙（默认）"), swatches);
    current_theme_family_label_->setObjectName("cardInfoLabel");
    swatch_layout->addSpacing(4);
    swatch_layout->addWidget(current_theme_family_label_);
    family_row->addWidget(swatches);
    auto* mode_row = make_row(tr("主题模式"), tr("跟随系统时自动切换浅色或深色"));
    auto* theme_mode_segments = make_segments(
        theme_mode_buttons_, theme_mode_combo_,
        {tr("浅色"), tr("深色"), tr("跟随系统")});
    theme_mode_segments->setObjectName("themeModeSegmented");
    mode_row->addWidget(theme_mode_segments);
    auto* stats_row = make_row(tr("状态栏位置"), tr("侧栏显示实时速度，窗口底部可查看详细状态"));
    auto* position = new QComboBox(this);
    position->addItems({tr("侧栏底部"), tr("窗口底部")});
    position->hide();
    stats_row->addWidget(make_segments(status_position_buttons_, position,
                                      {tr("侧栏底部"), tr("窗口底部")}));
    connect(status_position_buttons_, &QButtonGroup::idClicked, this,
            [this](int id) { emit stats_bar_toggled(id == 0); });
    current_theme_label_ = new QLabel(this);
    current_theme_label_->hide();
    auto* view_row = make_row(tr("任务列表视图"), QString());
    view_row->addWidget(make_segments(task_view_buttons_, task_view_combo_,
                                      {tr("卡片"), tr("列表")}));
    connect(theme_family_combo_, &QComboBox::currentIndexChanged, this,
            [this](int index) { emit theme_family_changed(index); });
    connect(theme_mode_combo_, &QComboBox::currentIndexChanged, this,
            [this](int index) { emit theme_mode_changed(index); });
    connect(task_view_combo_, &QComboBox::currentIndexChanged, this,
            [this](int) { emit task_view_grid_changed(is_task_view_grid()); });

    return group;
}

QWidget* SettingsPage::create_playback_section_widget()
{
    auto* group = new QGroupBox(tr("播放"), this);
    auto* layout = new QFormLayout(group);
    layout->setSpacing(16);
    layout->setContentsMargins(16, 8, 16, 16);
    layout->setLabelAlignment(Qt::AlignRight);

    playback_player_combo_ = new QComboBox(this);
    playback_player_combo_->addItem(tr("系统默认（按文件关联）"));
    playback_player_combo_->addItem(QStringLiteral("mpv"));
    playback_player_combo_->addItem(QStringLiteral("PotPlayer"));
    playback_player_combo_->addItem(QStringLiteral("VLC"));
    playback_player_combo_->addItem(tr("自定义路径…"));
    layout->addRow(new QLabel(tr("播放器"), this), playback_player_combo_);

    auto* custom_row = new QHBoxLayout;
    playback_custom_path_edit_ = new QLineEdit(this);
    playback_custom_path_edit_->setPlaceholderText(QStringLiteral("/usr/bin/mpv"));
    custom_row->addWidget(playback_custom_path_edit_, 1);
    auto* browse = new QPushButton(tr("浏览…"), this);
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("选择播放器程序"));
        if (!path.isEmpty()) playback_custom_path_edit_->setText(path);
    });
    custom_row->addWidget(browse);
    layout->addRow(new QLabel(tr("自定义播放器"), this), custom_row);

    playback_stream_checkbox_ = new ui::SwitchButton(
        tr("边下边播（下载中的视频任务显示播放按钮）"), this);
    playback_stream_checkbox_->setChecked(true);
    layout->addRow(new QLabel(tr("边下边播"), this), playback_stream_checkbox_);

    playback_buffer_spin_ = new QSpinBox(this);
    playback_buffer_spin_->setRange(1, 60);
    playback_buffer_spin_->setValue(5);
    playback_buffer_spin_->setSuffix(tr(" 秒"));
    layout->addRow(new QLabel(tr("可播放缓冲阈值"), this), playback_buffer_spin_);

    auto* note = new QLabel(
        tr("支持 MP4（faststart / fragmented）、MKV、TS / m3u8；播放走所选播放器。"
           "moov 在尾的 MP4 需更多缓冲。点击任务行的播放按钮即调起此处选择的播放器。"), this);
    note->setObjectName("summaryCaption");
    note->setWordWrap(true);
    layout->addRow(note);

    // 自持久化（playback/*；MainWindow 播放时直接读）
    const auto persist = [this] {
        QSettings settings;
        settings.setValue(QStringLiteral("playback/player"), playback_player_combo_->currentIndex());
        settings.setValue(QStringLiteral("playback/custom_path"),
                          playback_custom_path_edit_->text().trimmed());
        settings.setValue(QStringLiteral("playback/stream_enabled"),
                          playback_stream_checkbox_->isChecked());
        settings.setValue(QStringLiteral("playback/buffer_seconds"),
                          playback_buffer_spin_->value());
    };
    connect(playback_player_combo_, &QComboBox::currentIndexChanged, this,
            [this, persist](int index) {
                playback_custom_path_edit_->setEnabled(index == 4);
                persist();
            });
    connect(playback_custom_path_edit_, &QLineEdit::editingFinished, this, persist);
    connect(playback_stream_checkbox_, &QCheckBox::toggled, this, [persist](bool) { persist(); });
    connect(playback_buffer_spin_, &QSpinBox::valueChanged, this, [persist](int) { persist(); });

    // 初始值回显
    const QSettings settings;
    playback_player_combo_->setCurrentIndex(
        qBound(0, settings.value(QStringLiteral("playback/player"), 0).toInt(), 4));
    playback_custom_path_edit_->setText(
        settings.value(QStringLiteral("playback/custom_path")).toString());
    playback_custom_path_edit_->setEnabled(playback_player_combo_->currentIndex() == 4);
    playback_stream_checkbox_->setChecked(
        settings.value(QStringLiteral("playback/stream_enabled"), true).toBool());
    playback_buffer_spin_->setValue(
        settings.value(QStringLiteral("playback/buffer_seconds"), 5).toInt());

    return group;
}

QWidget* SettingsPage::create_advanced_section_widget()
{
    auto* group = new QGroupBox(tr("高级"), this);
    auto* layout = new QFormLayout(group);
    layout->setSpacing(16);
    layout->setContentsMargins(16, 8, 16, 16);
    layout->setLabelAlignment(Qt::AlignRight);

    log_level_combo_ = new QComboBox(this);
    log_level_combo_->addItem(tr("标准"));
    log_level_combo_->addItem(tr("详细"));
    const QSettings settings;
    log_level_combo_->setCurrentIndex(
        qBound(0, settings.value(QStringLiteral("desktop/log_level"), 0).toInt(), 1));
    connect(log_level_combo_, &QComboBox::currentIndexChanged, this, [](int index) {
        QSettings().setValue(QStringLiteral("desktop/log_level"), index);
    });
    layout->addRow(new QLabel(tr("日志级别"), this), log_level_combo_);

    auto* note = new QLabel(tr("详细日志仅用于排查问题。"), this);
    note->setObjectName("summaryCaption");
    note->setWordWrap(true);
    layout->addRow(note);

    return group;
}

}
