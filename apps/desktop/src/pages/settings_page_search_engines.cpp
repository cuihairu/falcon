/**
 * @file settings_page_search_engines.cpp
 * @brief Settings page search engines section (UI-UX-002)
 * @author Falcon Team
 * @date 2025-12-28
 */

#include "settings_page.hpp"

#include "dialogs/search_engine_dialog.hpp"
#include "services/resource_site_policy.hpp"
#include "services/search_engine_catalog.hpp"
#include "widgets/ui_components.hpp"

#include <QFontMetrics>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QPushButton>
#include <QStringList>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace falcon::desktop {

using resource_site_policy::CandidateSite;

namespace {

QString domain_of(const CatalogEngine& engine)
{
    const QUrl url(QString::fromStdString(engine.base_url));
    const QString host = url.host();
    return host.isEmpty() ? QString::fromStdString(engine.base_url) : host;
}

QString rule_summary(const CatalogEngine& engine)
{
    QStringList parts;
    parts << QString::fromStdString(engine.response_format.empty()
                                        ? "html"
                                        : engine.response_format);
    parts << QObject::tr("权重 %1").arg(QString::number(engine.weight, 'f', 1));
    parts << QObject::tr("解析规则 %1 项").arg(static_cast<int>(engine.selectors.size()));
    parts << QObject::tr("参数 %1 项").arg(static_cast<int>(engine.params.size()));
    return parts.join(QStringLiteral(" · "));
}

} // namespace

void SettingsPage::set_candidate_sites(
    const std::vector<CandidateSite>& candidates)
{
    candidate_sites_ = candidates;
    rebuild_candidate_site_rows();
    if (search_engine_rows_host_) {
        rebuild_search_engine_rows();
    }
}

QWidget* SettingsPage::create_search_engines_section_widget()
{
    auto* group = new QGroupBox(tr("资源站（发现引擎）"), this);

    auto* layout = new QVBoxLayout(group);
    layout->setSpacing(12);
    layout->setContentsMargins(16, 8, 16, 16);

    // 首次使用生成全 disabled 示例模板（已有配置绝不覆盖）
    search_config_path_ = SearchEngineCatalog::default_path();
    SearchEngineCatalog::ensure_default(search_config_path_);

    // 摘要与保存反馈（自动保存 / 读取失败 / 写入失败回滚）
    auto* summary_row = new QHBoxLayout();
    auto* summary_box = new QVBoxLayout();
    summary_box->setSpacing(3);
    resource_site_summary_ = new QLabel(this);
    resource_site_summary_->setObjectName(QStringLiteral("resourceSiteSummary"));
    resource_site_summary_->setWordWrap(true);
    summary_box->addWidget(resource_site_summary_);
    resource_site_summary_detail_ = new QLabel(this);
    resource_site_summary_detail_->setObjectName(QStringLiteral("resourceSiteSummaryDetail"));
    resource_site_summary_detail_->setWordWrap(true);
    summary_box->addWidget(resource_site_summary_detail_);
    summary_row->addLayout(summary_box, 1);
    resource_site_retry_ = new QPushButton(tr("重试"), this);
    resource_site_retry_->setObjectName(QStringLiteral("resourceSiteRetry"));
    resource_site_retry_->hide();
    connect(resource_site_retry_, &QPushButton::clicked, this, [this]() {
        auto retry = resource_site_retry_action_;
        if (retry) retry();
        else rebuild_search_engine_rows();
    });
    summary_row->addWidget(resource_site_retry_, 0, Qt::AlignVCenter);
    layout->addLayout(summary_row);

    resource_site_feedback_ = new QLabel(this);
    resource_site_feedback_->setObjectName(QStringLiteral("resourceSiteFeedback"));
    resource_site_feedback_->setWordWrap(true);
    layout->addWidget(resource_site_feedback_);

    // 引擎行容器（rebuild_search_engine_rows 单点重建；勾选态以磁盘为准，
    // 与发现页搜索同读一份文件）
    search_engine_rows_host_ = new QWidget(this);
    search_engine_rows_host_->setObjectName(QStringLiteral("resourceSiteRows"));
    auto* rows_layout = new QVBoxLayout(search_engine_rows_host_);
    rows_layout->setContentsMargins(0, 0, 0, 0);
    rows_layout->setSpacing(8);
    layout->addWidget(search_engine_rows_host_);
    rebuild_search_engine_rows();

    // 高级区域：权重、解析规则、配置文件入口与候选站点模板。
    // 候选站点仅作为模板由用户显式选择；生产默认不内置任何第三方站点。
    auto* advanced_toggle = new QToolButton(this);
    advanced_toggle->setObjectName(QStringLiteral("resourceSiteAdvancedToggle"));
    advanced_toggle->setText(tr("高级配置与候选站点"));
    advanced_toggle->setCheckable(true);
    advanced_toggle->setChecked(false);
    advanced_toggle->setArrowType(Qt::RightArrow);
    advanced_toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    layout->addWidget(advanced_toggle);

    resource_site_advanced_ = new QWidget(this);
    resource_site_advanced_->setObjectName(QStringLiteral("resourceSiteAdvanced"));
    resource_site_advanced_->hide();
    auto* advanced_layout = new QVBoxLayout(resource_site_advanced_);
    advanced_layout->setContentsMargins(8, 4, 8, 4);
    advanced_layout->setSpacing(8);
    auto* advanced_note = new QLabel(
        tr("站点启停、新增、编辑与删除均自动写盘并即时生效于下一次搜索，无需额外「应用」按钮；权重、解析规则与配置文件入口仅在高级区域查看。"),
        this);
    advanced_note->setObjectName(QStringLiteral("settingsRowDesc"));
    advanced_note->setWordWrap(true);
    advanced_layout->addWidget(advanced_note);
    advanced_layout->addWidget(create_search_engine_rules_host());

    auto* candidate_note = new QLabel(
        tr("候选站点模板：标明用途与请求目的地；加入后默认关闭，不会自动联网。"),
        this);
    candidate_note->setObjectName(QStringLiteral("settingsRowDesc"));
    candidate_note->setWordWrap(true);
    advanced_layout->addWidget(candidate_note);
    candidate_site_rows_host_ = new QWidget(resource_site_advanced_);
    candidate_site_rows_host_->setObjectName(QStringLiteral("candidateSiteRows"));
    auto* candidate_layout = new QVBoxLayout(candidate_site_rows_host_);
    candidate_layout->setContentsMargins(0, 0, 0, 0);
    candidate_layout->setSpacing(6);
    advanced_layout->addWidget(candidate_site_rows_host_);
    rebuild_candidate_site_rows();

    auto* path_label = new QLabel(
        tr("配置文件: %1").arg(QString::fromStdString(search_config_path_)), this);
    path_label->setObjectName(QStringLiteral("searchConfigPathLabel"));
    path_label->setWordWrap(true);
    path_label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    advanced_layout->addWidget(path_label);

    connect(advanced_toggle, &QToolButton::toggled, this,
            [this, advanced_toggle](bool checked) {
                resource_site_advanced_->setVisible(checked);
                advanced_toggle->setArrowType(checked ? Qt::DownArrow
                                                      : Qt::RightArrow);
            });
    layout->addWidget(resource_site_advanced_);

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
        const bool ok = SearchEngineCatalog(search_config_path_)
                            .set_global_settings(updated);
        set_resource_site_feedback(
            ok ? tr("全局搜索参数已自动保存，下次搜索生效")
               : tr("全局搜索参数写入失败，原配置文件未改动；请检查文件后重试"),
            !ok, [this, updated]() {
                if (SearchEngineCatalog(search_config_path_)
                        .set_global_settings(updated)) {
                    set_resource_site_feedback(tr("全局搜索参数已自动保存"));
                    rebuild_search_engine_rows();
                }
            });
        if (ok) rebuild_search_engine_rows();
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

    auto* action_row = new QHBoxLayout;
    auto* add_button = new QPushButton(tr("添加引擎"), this);
    add_button->setObjectName(QStringLiteral("addSearchEngineButton"));
    add_button->setProperty("primary", true);
    connect(add_button, &QPushButton::clicked,
            this, &SettingsPage::on_add_search_engine);
    action_row->addWidget(add_button);
    action_row->addStretch();
    layout->addLayout(action_row);

    // add_button 在 rebuild_search_engine_rows 之后才创建，补一次状态同步
    {
        SearchEngineCatalog catalog(search_config_path_);
        refresh_resource_site_summary(catalog.load(), catalog.engines());
    }

    return group;
}

QWidget* SettingsPage::create_search_engine_rules_host()
{
    auto* host = new QWidget(this);
    host->setObjectName(QStringLiteral("searchEngineRules"));
    auto* rows = new QVBoxLayout(host);
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setSpacing(6);
    return host;
}

void SettingsPage::set_resource_site_feedback(const QString& text,
                                              bool allow_retry,
                                              std::function<void()> retry)
{
    if (resource_site_feedback_) resource_site_feedback_->setText(text);
    resource_site_retry_action_ = allow_retry ? std::move(retry)
                                              : std::function<void()>{};
    if (resource_site_retry_) {
        resource_site_retry_->setVisible(allow_retry);
    }
}

void SettingsPage::refresh_resource_site_summary(
    bool loaded, const std::vector<CatalogEngine>& engines)
{
    const auto summary = resource_site_policy::make_summary(loaded, engines);
    if (resource_site_summary_) {
        resource_site_summary_->setText(QString::fromStdString(summary.title));
    }
    if (resource_site_summary_detail_) {
        const QString detail = summary.enabled_names.empty()
                                   ? QString::fromStdString(summary.detail)
                                   : tr("%1：%2")
                                         .arg(QString::fromStdString(summary.detail),
                                              QString::fromStdString(
                                                  [&]() {
                                                      std::string joined;
                                                      for (std::size_t i = 0;
                                                           i < summary.enabled_names.size();
                                                           ++i) {
                                                          if (i) joined += " · ";
                                                          joined += summary.enabled_names[i];
                                                      }
                                                      return joined;
                                                  }()));
        resource_site_summary_detail_->setText(detail);
    }
    if (auto* add = findChild<QPushButton*>("addSearchEngineButton")) {
        add->setEnabled(loaded);
    }
    if (summary.state == resource_site_policy::ConfigState::ReadError) {
        set_resource_site_feedback(
            tr("读取失败，原配置文件未改动；请检查格式后重试。"), true,
            [this]() { rebuild_search_engine_rows(); });
    }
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
    const bool loaded = catalog.load();
    const auto& engines = catalog.engines();
    refresh_resource_site_summary(loaded, engines);
    if (auto* rules = findChild<QWidget*>("searchEngineRules")) {
        auto* rules_layout = static_cast<QVBoxLayout*>(rules->layout());
        while (auto* item = rules_layout->takeAt(0)) {
            if (auto* widget = item->widget()) widget->deleteLater();
            delete item;
        }
        for (const auto& engine : engines) {
            auto* line = new QLabel(
                tr("%1 · %2 · 域名 %3")
                    .arg(QString::fromStdString(engine.name),
                         rule_summary(engine), domain_of(engine)),
                rules);
            line->setObjectName(QStringLiteral("settingsRowDesc"));
            line->setWordWrap(true);
            rules_layout->addWidget(line);
        }
        rules_layout->addStretch();
    }

    if (!loaded) {
        auto* err_label = new QLabel(
            tr("engines.json 无法解析（格式无效），请手工修正文件内容后重试（勾选/编辑等操作会给出提示，且不会覆盖原文件）。"),
            this);
        err_label->setObjectName("resourceSiteReadError");
        err_label->setWordWrap(true);
        rows_layout->addWidget(err_label);
        return;
    }

    if (engines.empty()) {
        auto* empty_label = new QLabel(
            tr("尚未添加资源站：点「添加引擎」填写自定义站点，或展开「高级配置与候选站点」选择候选模板。"),
            this);
        empty_label->setObjectName("resourceSiteEmpty");
        empty_label->setWordWrap(true);
        rows_layout->addWidget(empty_label);
    }

    const QFontMetrics metrics(font());
    for (const auto& engine : engines) {
        const QString engine_name = QString::fromStdString(engine.name);
        auto* row = new QWidget(search_engine_rows_host_);
        row->setObjectName(QStringLiteral("resourceSiteRow"));
        auto* row_layout = new QHBoxLayout(row);
        row_layout->setContentsMargins(0, 0, 0, 0);
        row_layout->setSpacing(8);

        auto* check = new ui::SwitchButton(row);
        check->setObjectName(QStringLiteral("resourceSiteToggle"));
        check->setAccessibleName(tr("启用 %1").arg(engine_name));
        check->setChecked(engine.enabled);
        check->setToolTip(tr("%1\n勾选即启用该引擎（自动写盘，下次搜索生效）。")
                              .arg(QString::fromStdString(engine.base_url)));

        auto* state_label = new QLabel(
            QString::fromUtf8(resource_site_policy::enabled_label(engine.enabled)),
            row);
        state_label->setObjectName(QStringLiteral("resourceSiteState"));
        state_label->setFixedWidth(52);

        auto* name_label = new QLabel(engine_name, row);
        name_label->setObjectName(QStringLiteral("resourceSiteName"));
        name_label->setToolTip(engine_name);

        const QString domain = domain_of(engine);
        auto* url_label = new QLabel(
            metrics.elidedText(domain, Qt::ElideMiddle, 220), row);
        url_label->setObjectName(QStringLiteral("resourceSiteDomain"));
        url_label->setToolTip(QString::fromStdString(engine.base_url));
        row_layout->addWidget(check);
        row_layout->addWidget(state_label);
        row_layout->addWidget(name_label);
        row_layout->addWidget(url_label, 1);

        connect(check, &QCheckBox::toggled, this,
                [this, check, state_label, engine_name, was = engine.enabled](bool checked) {
                    const auto feedback = resource_site_policy::toggle_feedback(
                        SearchEngineCatalog(search_config_path_)
                            .set_enabled(engine_name.toStdString(), checked),
                        checked, engine_name.toStdString());
                    if (!feedback.keep_desired) {
                        const QSignalBlocker blocker(check);
                        check->setChecked(was);
                        set_resource_site_feedback(
                            QString::fromStdString(feedback.message), true,
                            [this, check, engine_name, was]() {
                                auto retry_feedback =
                                    resource_site_policy::toggle_feedback(
                                        SearchEngineCatalog(search_config_path_)
                                            .set_enabled(engine_name.toStdString(),
                                                         !was),
                                        !was, engine_name.toStdString());
                                if (retry_feedback.keep_desired) {
                                    const QSignalBlocker blocker(check);
                                    check->setChecked(!was);
                                    set_resource_site_feedback(
                                        QString::fromStdString(retry_feedback.message));
                                    rebuild_search_engine_rows();
                                } else {
                                    set_resource_site_feedback(
                                        QString::fromStdString(retry_feedback.message),
                                        true);
                                }
                            });
                        return;
                    }
                    state_label->setText(QString::fromUtf8(
                        resource_site_policy::enabled_label(checked)));
                    set_resource_site_feedback(QString::fromStdString(feedback.message));
                    SearchEngineCatalog refreshed(search_config_path_);
                    if (refreshed.load()) {
                        refresh_resource_site_summary(true, refreshed.engines());
                    }
                });

        auto* edit_button = new QPushButton(tr("编辑"), row);
        edit_button->setObjectName(QStringLiteral("rowActionButton"));
        connect(edit_button, &QPushButton::clicked, this,
                [this, engine_name] { on_edit_search_engine(engine_name); });
        row_layout->addWidget(edit_button);

        auto* delete_button = new QPushButton(tr("删除"), row);
        delete_button->setObjectName(QStringLiteral("rowActionButton"));
        connect(delete_button, &QPushButton::clicked, this,
                [this, engine_name] { on_delete_search_engine(engine_name); });
        row_layout->addWidget(delete_button);

        rows_layout->addWidget(row);
    }
    rows_layout->addStretch();
}

void SettingsPage::rebuild_candidate_site_rows()
{
    if (!candidate_site_rows_host_) return;
    auto* layout = static_cast<QVBoxLayout*>(candidate_site_rows_host_->layout());
    while (auto* item = layout->takeAt(0)) {
        if (auto* widget = item->widget()) widget->deleteLater();
        delete item;
    }
    SearchEngineCatalog catalog(search_config_path_);
    const bool loaded = catalog.load();
    for (const auto& candidate : candidate_sites_) {
        if (loaded &&
            std::any_of(catalog.engines().begin(), catalog.engines().end(),
                        [&](const CatalogEngine& e) {
                            return e.name == candidate.name;
                        })) {
            continue;
        }
        auto* row = new QWidget(candidate_site_rows_host_);
        row->setObjectName(QStringLiteral("candidateSiteRow"));
        auto* row_layout = new QHBoxLayout(row);
        row_layout->setContentsMargins(0, 0, 0, 0);
        row_layout->setSpacing(8);
        auto* label = new QLabel(
            QString::fromStdString(resource_site_policy::candidate_label(candidate)),
            row);
        label->setObjectName(QStringLiteral("settingsRowDesc"));
        label->setWordWrap(true);
        label->setToolTip(
            QString::fromStdString(resource_site_policy::candidate_confirmation(candidate)));
        auto* add = new QPushButton(tr("选择并添加"), row);
        add->setObjectName(QStringLiteral("candidateSiteAddButton"));
        add->setEnabled(loaded);
        connect(add, &QPushButton::clicked, this, [this, candidate]() {
            const auto reply = QMessageBox::question(
                this, tr("添加候选站点"),
                QString::fromStdString(
                    resource_site_policy::candidate_confirmation(candidate)),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (reply != QMessageBox::Yes) return;
            if (!SearchEngineCatalog(search_config_path_)
                     .upsert_engine(
                         resource_site_policy::candidate_to_engine(candidate))) {
                set_resource_site_feedback(
                    tr("写入失败，原配置文件未改动；可检查文件后重试。"), true,
                    [this, candidate]() { rebuild_candidate_site_rows(); });
                return;
            }
            set_resource_site_feedback(tr("候选站点已添加但保持关闭；启用并搜索前不会联网。"));
            rebuild_search_engine_rows();
            rebuild_candidate_site_rows();
        });
        row_layout->addWidget(label, 1);
        row_layout->addWidget(add, 0, Qt::AlignVCenter);
        layout->addWidget(row);
    }
    layout->addStretch();
}

void SettingsPage::on_add_search_engine()
{
    SearchEngineCatalog catalog(search_config_path_);
    if (!catalog.load()) {
        set_resource_site_feedback(
            tr("读取失败，原配置文件未改动；请检查格式后重试。"), true,
            [this]() { rebuild_search_engine_rows(); });
        return;
    }
    QStringList existing_names;
    for (const auto& engine : catalog.engines()) {
        existing_names << QString::fromStdString(engine.name);
    }
    SearchEngineDialog dialog(tr("添加搜索引擎"), CatalogEngine{},
                              existing_names, this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    if (!SearchEngineCatalog(search_config_path_).upsert_engine(dialog.engine())) {
        set_resource_site_feedback(
            tr("添加失败：engines.json 无法解析或写入失败，原文件未改动。"), true,
            [this]() { on_add_search_engine(); });
        return;
    }
    set_resource_site_feedback(tr("已自动保存新站点（默认关闭），下次搜索生效。"));
    rebuild_search_engine_rows();
    rebuild_candidate_site_rows();
}

void SettingsPage::on_edit_search_engine(const QString& name)
{
    SearchEngineCatalog catalog(search_config_path_);
    if (!catalog.load()) {
        set_resource_site_feedback(
            tr("编辑失败：engines.json 无法解析，原文件未改动。"), true,
            [this]() { rebuild_search_engine_rows(); });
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
        set_resource_site_feedback(
            tr("编辑失败：engines.json 无法解析或写入失败，原文件未改动。"), true,
            [this, name]() { on_edit_search_engine(name); });
        return;
    }
    if (!SearchEngineCatalog(search_config_path_).upsert_engine(updated)) {
        set_resource_site_feedback(
            tr("编辑失败：engines.json 无法解析或写入失败，原文件未改动。"), true,
            [this, name]() { on_edit_search_engine(name); });
        return;
    }
    set_resource_site_feedback(tr("已自动保存站点修改与自定义规则，下次搜索生效。"));
    rebuild_search_engine_rows();
    rebuild_candidate_site_rows();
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
        set_resource_site_feedback(
            tr("删除失败：engines.json 无法解析、写入失败或条目已不存在，原文件未改动。"),
            true, [this, name]() { on_delete_search_engine(name); });
        rebuild_search_engine_rows();
        return;
    }
    set_resource_site_feedback(tr("已自动删除站点，下次搜索生效。"));
    rebuild_search_engine_rows();
    rebuild_candidate_site_rows();
}

} // namespace falcon::desktop
