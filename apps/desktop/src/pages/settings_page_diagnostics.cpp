#include "settings_page.hpp"

#include "../widgets/ui_components.hpp"

#include "../services/diagnostics_store.hpp"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QFileDialog>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidgetItem>
#include <QVBoxLayout>

namespace falcon::desktop {

void SettingsPage::set_diagnostics_crash_collection_enabled(bool enabled)
{
    if (diagnostics_crash_checkbox_) diagnostics_crash_checkbox_->setChecked(enabled);
}

void SettingsPage::set_diagnostics_stall_monitoring_enabled(bool enabled)
{
    if (diagnostics_stall_checkbox_) diagnostics_stall_checkbox_->setChecked(enabled);
}

void SettingsPage::set_diagnostics_auto_send_enabled(bool enabled)
{
    if (diagnostics_auto_send_checkbox_) diagnostics_auto_send_checkbox_->setChecked(enabled);
}

void SettingsPage::set_diagnostics_upload_endpoint(const QString& endpoint)
{
    if (!diagnostics_endpoint_edit_) return;
    const QSignalBlocker blocker(diagnostics_endpoint_edit_);
    diagnostics_endpoint_edit_->setText(endpoint);
}

void SettingsPage::set_diagnostics_retention_days(int days)
{
    if (diagnostics_retention_spin_) diagnostics_retention_spin_->setValue(days);
}

void SettingsPage::set_diagnostics_capacity_mb(int mb)
{
    if (diagnostics_capacity_spin_) diagnostics_capacity_spin_->setValue(mb);
}

bool SettingsPage::is_diagnostics_crash_collection_enabled() const
{
    return diagnostics_crash_checkbox_ && diagnostics_crash_checkbox_->isChecked();
}

bool SettingsPage::is_diagnostics_stall_monitoring_enabled() const
{
    return diagnostics_stall_checkbox_ && diagnostics_stall_checkbox_->isChecked();
}

bool SettingsPage::is_diagnostics_auto_send_enabled() const
{
    return diagnostics_auto_send_checkbox_ && diagnostics_auto_send_checkbox_->isChecked();
}

QString SettingsPage::get_diagnostics_upload_endpoint() const
{
    return diagnostics_endpoint_edit_ ? diagnostics_endpoint_edit_->text().trimmed()
                                      : QString();
}

int SettingsPage::get_diagnostics_retention_days() const
{
    return diagnostics_retention_spin_ ? diagnostics_retention_spin_->value() : 30;
}

int SettingsPage::get_diagnostics_capacity_mb() const
{
    return diagnostics_capacity_spin_ ? diagnostics_capacity_spin_->value() : 100;
}

void SettingsPage::refresh_diagnostics_reports()
{
    if (!diagnostics_table_) return;

    diagnostics_table_->setRowCount(0);
    const auto reports = DiagnosticsStore::list(DiagnosticsPolicy::default_directory());
    diagnostics_table_->setRowCount(static_cast<int>(reports.size()));
    for (int row = 0; row < static_cast<int>(reports.size()); ++row) {
        const auto& report = reports[static_cast<std::size_t>(row)];
        auto* time = new QTableWidgetItem(QString::fromStdString(report.created_at));
        time->setData(Qt::UserRole, QString::fromStdString(report.id));
        diagnostics_table_->setItem(row, 0, time);
        diagnostics_table_->setItem(
            row, 1,
            new QTableWidgetItem(report.kind == "stall" ? tr("主线程卡顿")
                                                       : QString::fromStdString(report.kind)));
        diagnostics_table_->setItem(
            row, 2, new QTableWidgetItem(QString::fromStdString(report.summary)));
        diagnostics_table_->setItem(
            row, 3,
            new QTableWidgetItem(tr("%1 KB").arg(report.bytes / 1024)));
    }
}

void SettingsPage::export_selected_diagnostics()
{
    if (!diagnostics_table_ || diagnostics_table_->currentRow() < 0) {
        QMessageBox::information(this, tr("导出诊断报告"), tr("请先选择一条报告。"));
        return;
    }
    auto* item = diagnostics_table_->item(diagnostics_table_->currentRow(), 0);
    if (!item) return;
    const std::string id = item->data(Qt::UserRole).toString().toStdString();

    const auto answer = QMessageBox::question(
        this, tr("导出诊断报告"),
        tr("默认导出脱敏摘要。原始转储可能包含进程内存中的文件名、链接或凭据，是否同时导出原始转储？"),
        QMessageBox::No | QMessageBox::Yes, QMessageBox::No);
    const bool include_raw = answer == QMessageBox::Yes;

    const QString path = QFileDialog::getSaveFileName(
        this, tr("导出诊断报告"), QStringLiteral("falcon-diagnostic.json"),
        QStringLiteral("JSON (*.json)"));
    if (path.isEmpty()) return;

    std::string error;
    if (!DiagnosticsStore::export_report(DiagnosticsPolicy::default_directory(), id,
                                         path.toStdString(), include_raw, error)) {
        QMessageBox::warning(this, tr("导出失败"),
                             QString::fromStdString(error));
        return;
    }
    if (include_raw) {
        QMessageBox::information(this, tr("导出诊断报告"),
                                 tr("摘要与原始转储已导出，请妥善保管原始转储。"));
    }
}

void SettingsPage::delete_selected_diagnostics()
{
    if (!diagnostics_table_ || diagnostics_table_->currentRow() < 0) {
        QMessageBox::information(this, tr("删除诊断报告"), tr("请先选择一条报告。"));
        return;
    }
    auto* item = diagnostics_table_->item(diagnostics_table_->currentRow(), 0);
    if (!item) return;
    DiagnosticsStore::remove_report(DiagnosticsPolicy::default_directory(),
                                    item->data(Qt::UserRole).toString().toStdString());
    refresh_diagnostics_reports();
}

void SettingsPage::clear_diagnostics_reports()
{
    const auto answer = QMessageBox::question(
        this, tr("清理诊断报告"), tr("确定删除本机全部诊断报告吗？此操作不可撤销。"),
        QMessageBox::No | QMessageBox::Yes, QMessageBox::No);
    if (answer != QMessageBox::Yes) return;
    DiagnosticsStore::clear_reports(DiagnosticsPolicy::default_directory());
    refresh_diagnostics_reports();
}

QWidget* SettingsPage::create_diagnostics_section_widget()
{
    auto* group = new QGroupBox(tr("诊断与崩溃报告"), this);
    auto* layout = new QVBoxLayout(group);
    layout->setSpacing(12);
    layout->setContentsMargins(16, 8, 16, 16);

    auto* hint = new QLabel(
        tr("诊断报告默认只保存在本机。只有在您勾选授权并填写服务地址后，才会发送脱敏摘要；原始转储永不自动发送，导出需单独确认。"),
        group);
    hint->setObjectName(QStringLiteral("settingsRowDesc"));
    hint->setWordWrap(true);
    layout->addWidget(hint);

    // Rows share the settings-row shape: separator, 13px title, 12px
    // description, control on the right (same as the other settings cards).
    const auto add_row = [this, layout](const QString& title, const QString& description) {
        if (layout->count() > 0) {
            layout->addSpacing(12);
            auto* separator = new QFrame(this);
            separator->setObjectName(QStringLiteral("settingsRowSeparator"));
            separator->setFixedHeight(1);
            layout->addWidget(separator);
            layout->addSpacing(12);
        }
        auto* row = new QHBoxLayout();
        row->setSpacing(14);
        auto* labels = new QVBoxLayout();
        labels->setSpacing(5);
        auto* name = new QLabel(title, this);
        name->setObjectName(QStringLiteral("settingsRowTitle"));
        labels->addWidget(name);
        auto* hint = new QLabel(description, this);
        hint->setObjectName(QStringLiteral("settingsRowDesc"));
        hint->setWordWrap(true);
        labels->addWidget(hint);
        row->addLayout(labels, 1);
        layout->addLayout(row);
        return row;
    };

    auto add_toggle = [this, add_row](const QString& title, const QString& description,
                                      const char* object_name) -> QCheckBox* {
        auto* row = add_row(title, description);
        auto* toggle = new ui::SwitchButton(this);
        toggle->setObjectName(QString::fromLatin1(object_name));
        toggle->setAccessibleName(title);
        row->addWidget(toggle, 0, Qt::AlignVCenter);
        return toggle;
    };

    diagnostics_crash_checkbox_ = add_toggle(
        tr("本地崩溃采集"),
        tr("记录本机异常退出摘要；采集失败不影响应用启动。"),
        "diagnosticsCrashCollection");
    diagnostics_stall_checkbox_ = add_toggle(
        tr("主线程卡顿监测"),
        tr("记录阻塞开始时间、持续时间和采样栈；关闭后不再写入新的卡顿报告。"),
        "diagnosticsStallMonitoring");
    diagnostics_auto_send_checkbox_ = add_toggle(
        tr("自动发送摘要（可选）"),
        tr("默认关闭。勾选即表示授权向下方服务发送脱敏摘要；原始转储不参与自动发送，可随时撤回。"),
        "diagnosticsAutoSend");

    auto* endpoint_row = add_row(
        tr("诊断服务地址"),
        tr("仅上报类型、时间、摘要和采样栈；地址留空或开关关闭时不会外发。"));
    diagnostics_endpoint_edit_ = new QLineEdit(this);
    diagnostics_endpoint_edit_->setObjectName(
        QStringLiteral("diagnosticsEndpoint"));
    diagnostics_endpoint_edit_->setPlaceholderText(
        QStringLiteral("http://127.0.0.1:8790"));
    diagnostics_endpoint_edit_->setClearButtonEnabled(true);
    connect(diagnostics_endpoint_edit_, &QLineEdit::textChanged, this,
            &SettingsPage::settings_changed);
    endpoint_row->addWidget(diagnostics_endpoint_edit_, 0, Qt::AlignVCenter);

    auto* retention_row = add_row(
        tr("报告保留天数"), tr("超过保留天数的报告在启动时自动清理；0 表示不按天数清理。"));
    diagnostics_retention_spin_ = new QSpinBox(this);
    diagnostics_retention_spin_->setObjectName(QStringLiteral("diagnosticsRetentionDays"));
    diagnostics_retention_spin_->setRange(0, 365);
    diagnostics_retention_spin_->setSuffix(tr(" 天"));
    retention_row->addWidget(diagnostics_retention_spin_, 0, Qt::AlignVCenter);

    auto* capacity_row = add_row(
        tr("报告容量上限"), tr("超过容量时按时间先后淘汰最旧的报告。"));
    diagnostics_capacity_spin_ = new QSpinBox(this);
    diagnostics_capacity_spin_->setObjectName(QStringLiteral("diagnosticsCapacityMb"));
    diagnostics_capacity_spin_->setRange(1, 1024);
    diagnostics_capacity_spin_->setSuffix(QStringLiteral(" MB"));
    capacity_row->addWidget(diagnostics_capacity_spin_, 0, Qt::AlignVCenter);

    diagnostics_table_ = new QTableWidget(group);
    diagnostics_table_->setObjectName(QStringLiteral("diagnosticsTable"));
    diagnostics_table_->setColumnCount(4);
    diagnostics_table_->setHorizontalHeaderLabels(
        {tr("时间"), tr("类型"), tr("摘要"), tr("大小")});
    diagnostics_table_->horizontalHeader()->setSectionResizeMode(
        2, QHeaderView::Stretch);
    diagnostics_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    diagnostics_table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    diagnostics_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    diagnostics_table_->setMinimumHeight(160);
    layout->addWidget(diagnostics_table_);

    auto* actions = new QHBoxLayout();
    auto* refresh = new QPushButton(tr("刷新"), group);
    refresh->setObjectName(QStringLiteral("diagnosticsRefresh"));
    connect(refresh, &QPushButton::clicked, this,
            &SettingsPage::refresh_diagnostics_reports);
    auto* export_button = new QPushButton(tr("导出"), group);
    export_button->setObjectName(QStringLiteral("diagnosticsExport"));
    connect(export_button, &QPushButton::clicked, this,
            &SettingsPage::export_selected_diagnostics);
    auto* remove_button = new QPushButton(tr("删除选中"), group);
    remove_button->setObjectName(QStringLiteral("diagnosticsDelete"));
    connect(remove_button, &QPushButton::clicked, this,
            &SettingsPage::delete_selected_diagnostics);
    auto* clear_button = new QPushButton(tr("清空"), group);
    clear_button->setObjectName(QStringLiteral("diagnosticsClear"));
    connect(clear_button, &QPushButton::clicked, this,
            &SettingsPage::clear_diagnostics_reports);
    auto* withdraw_button = new QPushButton(tr("撤回已上报"), group);
    withdraw_button->setObjectName(QStringLiteral("diagnosticsWithdraw"));
    withdraw_button->setToolTip(tr("按本机安装标识请求服务端删除已上报摘要。"));
    connect(withdraw_button, &QPushButton::clicked, this,
            &SettingsPage::diagnostics_withdraw_requested);
    actions->addWidget(refresh);
    actions->addWidget(export_button);
    actions->addWidget(remove_button);
    actions->addWidget(clear_button);
    actions->addWidget(withdraw_button);
    actions->addStretch(1);
    layout->addLayout(actions);

    // Safe standalone defaults; MainWindow::load_settings() overrides these
    // with persisted policy on startup.
    diagnostics_crash_checkbox_->setChecked(true);
    diagnostics_stall_checkbox_->setChecked(true);
    diagnostics_auto_send_checkbox_->setChecked(false);
    set_diagnostics_upload_endpoint(QStringLiteral("http://127.0.0.1:8790"));
    diagnostics_retention_spin_->setValue(30);
    diagnostics_capacity_spin_->setValue(100);

    return group;
}

}  // namespace falcon::desktop
