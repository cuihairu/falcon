/**
 * @file settings_page_search_engines.cpp
 * @brief Settings page search engines section
 * @author Falcon Team
 * @date 2025-12-28
 */

#include "settings_page.hpp"

#include "../dialogs/search_engine_dialog.hpp"
#include "../services/search_engine_catalog.hpp"
#include "../widgets/ui_components.hpp"

#include <QFontMetrics>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QStringList>
#include <QVBoxLayout>

namespace falcon::desktop {

QWidget* SettingsPage::create_search_engines_section_widget()
{
    auto* group = new QGroupBox(tr("资源站（发现引擎）"), this);

    auto* layout = new QVBoxLayout(group);
    layout->setSpacing(12);
    layout->setContentsMargins(16, 8, 16, 16);

    // Card-top note: where this card is managed from and when edits apply.
    auto* top_note = new QLabel(
        tr("管理发现页使用的搜索引擎；增删改与勾选即时写盘，下一次搜索生效。"),
        this);
    top_note->setObjectName("settingsRowDesc");
    top_note->setWordWrap(true);
    layout->addWidget(top_note);

    // 首次使用生成全 disabled 示例模板（已有配置绝不覆盖）
    search_config_path_ = SearchEngineCatalog::default_path();
    SearchEngineCatalog::ensure_default(search_config_path_);

    // 引擎行容器（rebuild_search_engine_rows 单点重建；勾选态以磁盘为准，
    // 与发现页搜索同读一份文件）
    search_engine_rows_host_ = new QWidget(this);
    auto* rows_layout = new QVBoxLayout(search_engine_rows_host_);
    rows_layout->setContentsMargins(0, 0, 0, 0);
    rows_layout->setSpacing(8);
    layout->addWidget(search_engine_rows_host_);
    rebuild_search_engine_rows();

    // ---- 全局搜索参数（原型资源站组底部三行） -----------------------------
    // 数据面：engines.json global_settings；SearchService 每次搜索读取，
    // 真接 ResourceSearchManager（并发闸 / 单站超时）与宿主 HTTP 代理。
    CatalogGlobalSettings settings;
    {
        SearchEngineCatalog catalog(search_config_path_);
        if (catalog.load()) {
            settings = catalog.global_settings();
        }
    }

    auto* separator = new QFrame(this);
    separator->setFrameShape(QFrame::HLine);
    separator->setObjectName("settingsSeparator");
    layout->addWidget(separator);

    // Left title + sub-description rows (same shape as the settings rows in
    // the other cards), control on the right.
    const auto add_global_row = [this, layout](const QString& title,
                                               const QString& description) {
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

    auto* concurrency_row = add_global_row(
        tr("并发请求数"), tr("同时向几个站点发起搜索；超出的站点排队等待"));
    auto* concurrency_spin = new QSpinBox(this);
    concurrency_spin->setObjectName("searchConcurrencySpin");
    concurrency_spin->setRange(1, 16);
    concurrency_spin->setValue(settings.parallel_requests);
    concurrency_spin->setMaximumWidth(90);
    concurrency_row->addWidget(concurrency_spin, 0, Qt::AlignVCenter);

    auto* timeout_row = add_global_row(
        tr("超时时间"), tr("单个站点请求的超时时间"));
    auto* timeout_spin = new QSpinBox(this);
    timeout_spin->setObjectName("searchTimeoutSpin");
    timeout_spin->setRange(1, 300);
    timeout_spin->setSuffix(tr(" 秒"));
    timeout_spin->setValue(settings.timeout_seconds);
    timeout_spin->setMaximumWidth(110);
    timeout_row->addWidget(timeout_spin, 0, Qt::AlignVCenter);

    auto* proxy_row = add_global_row(
        tr("出站代理"), tr("启用后经指定 HTTP 代理访问资源站"));
    auto* proxy_check = new ui::SwitchButton(this);
    proxy_check->setObjectName("searchProxyCheck");
    proxy_check->setAccessibleName(tr("启用出站代理"));
    proxy_check->setChecked(settings.proxy_enabled);
    proxy_row->addWidget(proxy_check, 0, Qt::AlignVCenter);

    auto* proxy_host = new QLineEdit(this);
    proxy_host->setObjectName("searchProxyHostEdit");
    proxy_host->setPlaceholderText(tr("代理主机，如 127.0.0.1"));
    proxy_host->setText(QString::fromStdString(settings.proxy_host));
    proxy_host->setEnabled(settings.proxy_enabled);
    proxy_row->addWidget(proxy_host, 1);

    auto* proxy_port = new QSpinBox(this);
    proxy_port->setObjectName("searchProxyPortSpin");
    proxy_port->setRange(0, 65535);
    proxy_port->setSpecialValueText(tr("端口"));
    proxy_port->setMaximumWidth(110);
    proxy_port->setValue(settings.proxy_port);
    proxy_port->setEnabled(settings.proxy_enabled);
    proxy_row->addWidget(proxy_port, 0, Qt::AlignVCenter);

    const auto persist_global = [this, concurrency_spin, timeout_spin,
                                 proxy_check, proxy_host, proxy_port]() {
        CatalogGlobalSettings updated;
        updated.parallel_requests = concurrency_spin->value();
        updated.timeout_seconds = timeout_spin->value();
        updated.proxy_enabled = proxy_check->isChecked();
        updated.proxy_host = proxy_host->text().trimmed().toStdString();
        updated.proxy_port = proxy_port->value();
        SearchEngineCatalog(search_config_path_).set_global_settings(updated);
    };
    connect(concurrency_spin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [persist_global](int) { persist_global(); });
    connect(timeout_spin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [persist_global](int) { persist_global(); });
    connect(proxy_port, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [persist_global](int) { persist_global(); });
    connect(proxy_host, &QLineEdit::editingFinished,
            this, [persist_global]() { persist_global(); });
    connect(proxy_check, &QCheckBox::toggled, this,
            [persist_global, proxy_host, proxy_port](bool checked) {
                proxy_host->setEnabled(checked);
                proxy_port->setEnabled(checked);
                persist_global();
            });

    // 说明文字
    auto* desc_label = new QLabel(
        tr("搜索引擎由 engines.json 配置驱动（正则规则解析页面结果），Falcon 不内置任何第三方站点；此处增删改与勾选均即时生效（写盘 + 下次搜索生效）。"),
        this);
    desc_label->setWordWrap(true);
    desc_label->setObjectName("cardInfoLabel");
    layout->addWidget(desc_label);

    // 操作行：添加引擎 + 配置路径（文本可选中，方便高级编辑）
    auto* action_row = new QHBoxLayout;
    auto* add_button = new QPushButton(tr("添加引擎"), this);
    add_button->setObjectName("primaryButton");
    connect(add_button, &QPushButton::clicked,
            this, &SettingsPage::on_add_search_engine);
    action_row->addWidget(add_button);
    action_row->addStretch();
    auto* path_label = new QLabel(
        tr("配置文件: %1").arg(QString::fromStdString(search_config_path_)), this);
    path_label->setWordWrap(true);
    path_label->setObjectName("cardInfoLabel");
    path_label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    action_row->addWidget(path_label, 1);
    layout->addLayout(action_row);

    return group;
}

void SettingsPage::rebuild_search_engine_rows()
{
    if (!search_engine_rows_host_) {
        return;
    }
    auto* rows_layout =
        static_cast<QVBoxLayout*>(search_engine_rows_host_->layout());
    while (auto* item = rows_layout->takeAt(0)) {
        if (auto* widget = item->widget()) {
            widget->deleteLater();
        }
        delete item;
    }

    SearchEngineCatalog catalog(search_config_path_);
    if (!catalog.load()) {
        auto* err_label = new QLabel(
            tr("engines.json 无法解析（格式无效），请手工修正文件内容后重试（勾选/编辑等操作会给出提示）。"),
            this);
        err_label->setWordWrap(true);
        err_label->setObjectName("cardInfoLabel");
        rows_layout->addWidget(err_label);
        return;
    }

    if (catalog.engines().empty()) {
        auto* empty_label = new QLabel(
            tr("暂无搜索源——点下方「添加引擎」按表单填写，无需手工编辑配置文件。"),
            this);
        empty_label->setWordWrap(true);
        empty_label->setObjectName("cardInfoLabel");
        rows_layout->addWidget(empty_label);
    }

    const QFontMetrics metrics(font());
    for (const auto& engine : catalog.engines()) {
        const QString engine_name = QString::fromStdString(engine.name);
        auto* row = new QWidget(search_engine_rows_host_);
        auto* row_layout = new QHBoxLayout(row);
        row_layout->setContentsMargins(0, 0, 0, 0);
        row_layout->setSpacing(8);

        // 勾选 = 启停（set_enabled 单键翻转，其余字段原样保留）
        auto* box = new QCheckBox(engine_name, row);
        box->setChecked(engine.enabled);
        box->setToolTip(tr("%1\n勾选即启用该引擎（即时生效，下次搜索可见）。")
                            .arg(QString::fromStdString(engine.base_url)));
        connect(box, &QCheckBox::toggled, this,
                [path = search_config_path_, engine_name](bool checked) {
                    SearchEngineCatalog(path)
                        .set_enabled(engine_name.toStdString(), checked);
                });
        row_layout->addWidget(box);

        const QString base_url = QString::fromStdString(engine.base_url);
        auto* url_label = new QLabel(
            metrics.elidedText(base_url, Qt::ElideMiddle, 280), row);
        url_label->setObjectName("cardInfoLabel");
        url_label->setToolTip(base_url);
        row_layout->addWidget(url_label, 1);

        // 排序权重（todo UI-FIND-001）：行内可见，编辑对话框可改
        auto* weight_label = new QLabel(
            tr("权重 %1").arg(QString::number(engine.weight, 'f', 1)), row);
        weight_label->setObjectName("cardInfoLabel");
        weight_label->setToolTip(
            tr("排序权重：发现页合并结果按 置信度×权重 排序，越大越靠前（点「编辑」修改）"));
        row_layout->addWidget(weight_label);

        auto* edit_button = new QPushButton(tr("编辑"), row);
        edit_button->setObjectName("rowActionButton");
        connect(edit_button, &QPushButton::clicked, this,
                [this, engine_name] { on_edit_search_engine(engine_name); });
        row_layout->addWidget(edit_button);

        auto* delete_button = new QPushButton(tr("删除"), row);
        delete_button->setObjectName("rowActionButton");
        connect(delete_button, &QPushButton::clicked, this,
                [this, engine_name] { on_delete_search_engine(engine_name); });
        row_layout->addWidget(delete_button);

        rows_layout->addWidget(row);
    }
    rows_layout->addStretch();
}

void SettingsPage::on_add_search_engine()
{
    SearchEngineCatalog catalog(search_config_path_);
    QStringList existing_names;
    if (catalog.load()) {
        for (const auto& engine : catalog.engines()) {
            existing_names << QString::fromStdString(engine.name);
        }
    }
    SearchEngineDialog dialog(tr("添加搜索引擎"), CatalogEngine{},
                              existing_names, this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    if (!SearchEngineCatalog(search_config_path_).upsert_engine(dialog.engine())) {
        QMessageBox::warning(this, tr("添加失败"),
                             tr("engines.json 无法解析或写入失败，请手工检查该文件。"));
        return;
    }
    rebuild_search_engine_rows();
}

void SettingsPage::on_edit_search_engine(const QString& name)
{
    SearchEngineCatalog catalog(search_config_path_);
    if (!catalog.load()) {
        QMessageBox::warning(this, tr("编辑失败"),
                             tr("engines.json 无法解析，请手工修正后再试。"));
        return;
    }
    const CatalogEngine* found = nullptr;
    for (const auto& engine : catalog.engines()) {
        if (engine.name == name.toStdString()) {
            found = &engine;
            break;
        }
    }
    if (!found) {
        rebuild_search_engine_rows();
        return;
    }
    const CatalogEngine original = *found;
    QStringList existing_names;
    for (const auto& engine : catalog.engines()) {
        if (engine.name != original.name) {
            existing_names << QString::fromStdString(engine.name);
        }
    }
    SearchEngineDialog dialog(tr("编辑搜索引擎"), original, existing_names, this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const CatalogEngine updated = dialog.engine();
    if (updated.name != original.name
        && !SearchEngineCatalog(search_config_path_).remove_engine(original.name)) {
        QMessageBox::warning(this, tr("编辑失败"),
                             tr("engines.json 无法解析或写入失败，请手工检查该文件。"));
        return;
    }
    if (!SearchEngineCatalog(search_config_path_).upsert_engine(updated)) {
        QMessageBox::warning(this, tr("编辑失败"),
                             tr("engines.json 无法解析或写入失败，请手工检查该文件。"));
        return;
    }
    rebuild_search_engine_rows();
}

void SettingsPage::on_delete_search_engine(const QString& name)
{
    const auto answer = QMessageBox::question(
        this, tr("删除搜索引擎"),
        tr("确定删除「%1」吗？将直接从 engines.json 移除该条目。").arg(name));
    if (answer != QMessageBox::Yes) {
        return;
    }
    if (!SearchEngineCatalog(search_config_path_).remove_engine(name.toStdString())) {
        QMessageBox::warning(this, tr("删除失败"),
                             tr("engines.json 无法解析、写入失败或条目已不存在，请手工检查该文件。"));
        rebuild_search_engine_rows();
        return;
    }
    rebuild_search_engine_rows();
}

}
