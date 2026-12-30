#pragma once

#include "widgets/ui_components.hpp"
#include "utils/icon_utils.hpp"
#include "dialogs/plugin_permission_dialog.hpp"
#include "services/market_install_service.hpp"
#include "pages/remote_catalog_page.hpp"
#include <falcon/drives/market_permissions.hpp>
#include <falcon/drives/plugin_loader.hpp>
#include <falcon/storage/storage_presets.hpp>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QSysInfo>
#include <QUrl>
#include <QScrollArea>
#include <QScrollBar>
#include <functional>

namespace falcon::desktop {

class PluginMarket final : public QWidget {
public:
    explicit PluginMarket(std::function<void(const QString&)> configure, QWidget* parent)
        : QWidget(parent), configure_(std::move(configure))
    {
        setProperty("route", "plugins");
        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(24, 22, 24, 24);
        root->setSpacing(14);
        auto* header = ui::page_header(tr("插件市场"), this);
        search_ = ui::search_field(tr("搜索插件、浏览器或存储服务"), this);
        search_->setMaximumWidth(260);
        header->addWidget(search_);
        root->addLayout(header);
        tabs_ = new QButtonGroup(this);
        // ui-next：「已安装」为首 tab（管理优先，VS Code 式）
        root->addWidget(ui::tabs(tabs_, {tr("已安装"), tr("网盘"), tr("对象存储"),
                                        tr("官方浏览器扩展"), tr("第三方插件"),
                                        tr("远程目录")}, this),
                        0, Qt::AlignLeft);
        scroll_ = new QScrollArea(this);
        scroll_->setObjectName("gridScrollArea");
        scroll_->setWidgetResizable(true);
        scroll_->setFrameShape(QFrame::NoFrame);
        auto* body = new QWidget;
        rows_ = new QVBoxLayout(body);
        rows_->setContentsMargins(0, 0, 8, 0);
        rows_->setSpacing(10);
        scroll_->setWidget(body);
        root->addWidget(scroll_, 1);
        connect(search_, &QLineEdit::textChanged, this, &PluginMarket::refresh);
        connect(tabs_, &QButtonGroup::idClicked, this, &PluginMarket::refresh);
    }

protected:
    void showEvent(QShowEvent* e) override
    {
        QWidget::showEvent(e);
        refresh();
    }

private:
    enum Tab { Installed, Drives, ObjectStorage, Browsers, ThirdParty, RemoteCatalog };

    void refresh()
    {
        ui::clear_layout(rows_);
        list_card_ = nullptr;
        list_layout_ = nullptr;
        remote_catalog_page_ = nullptr;
        const auto query = search_->text().trimmed();
        const int tab = tabs_->checkedId();
        if (tab == RemoteCatalog) {
            if (!remote_catalog_page_) {
                const QString app_dir = QCoreApplication::applicationDirPath();
                const std::string plugins_dir =
                    (app_dir + QStringLiteral("/falcon/plugins")).toStdString();
                const std::string trust_store =
                    plugins_dir + "/.catalog-trust-roots.json";
                if (!network_) network_ = new QNetworkAccessManager(this);
                QString updater_exe = app_dir + QStringLiteral("/falcon-market-updater");
#ifdef _WIN32
                updater_exe += QStringLiteral(".exe");
#endif
                if (!QFileInfo::exists(updater_exe)) {
                    updater_exe = app_dir + QStringLiteral("/../falcon-market-updater");
#ifdef _WIN32
                    updater_exe += QStringLiteral(".exe");
#endif
                }
                remote_catalog_page_ = new RemoteCatalogPage(
                    trust_store, desktop_catalog_platform(),
#ifdef FALCON_VERSION_STRING
                    FALCON_VERSION_STRING,
#else
                    "0.1.0",
#endif
                    1u, make_qt_catalog_fetch(network_), current_iso_now(),
                    {}, QFileInfo::exists(updater_exe) ? updater_exe.toStdString() : std::string(),
                    this);
                rows_->addWidget(remote_catalog_page_);
            }
            rows_->addStretch();
            return;
        }
        if (tab == Installed) {
            // 已安装 = 内置能力（不可卸载）+ 本机已加载的第三方插件。
            // 引擎暂无插件停用/卸载接口，故仅展示来源徽标与加载状态。
            const auto installed = [this, &query](const QString& name,
                                                  const QString& description,
                                                  const QString& badge) {
                if ((name + description).contains(query, Qt::CaseInsensitive))
                    add_row(name, description, {}, {}, badge);
            };
            installed(tr("HTTP / HTTPS / FTP 下载"), tr("内置协议支持，随核心引擎提供。"), tr("内置"));
            installed(tr("BitTorrent / 磁力链接"), tr("内置 BT 引擎，支持做种与 DHT。"), tr("内置"));
            installed(tr("网盘与对象存储"), tr("内置存储预设（网盘 / S3 兼容），在对应标签页配置。"), tr("内置"));
            for (const auto& plugin : falcon::drives::PluginLoader::instance().loaded_plugins()) {
                const QString name = QString::fromStdString(plugin);
                if (name.contains(query, Qt::CaseInsensitive))
                    add_row(name, tr("已加载"), {}, {}, tr("第三方"));
            }
        } else if (tab == ThirdParty) {
            add_install_action_row();
            for (const auto& plugin : falcon::drives::PluginLoader::instance().loaded_plugins()) {
                const QString name = QString::fromStdString(plugin);
                if (name.contains(query, Qt::CaseInsensitive)) add_row(name, tr("本机已加载"), {});
            }
        } else if (tab == Browsers) {
            const auto extension = [this, &query](const QString& name, const QString& instructions,
                                                  const QString& filename) {
                if (!(tr("Falcon 官方浏览器扩展") + name + instructions).contains(query, Qt::CaseInsensitive))
                    return;
                const QUrl url(QStringLiteral("https://github.com/cuihairu/falcon/releases/download/nightly/") + filename);
                add_row(name, instructions, {}, url);
            };
            extension(tr("Falcon · Chrome、Edge 和 Brave"),
                      tr("解压后打开浏览器的扩展管理页，开启开发者模式，选择“加载已解压的扩展程序”，再选中解压目录。"),
                      QStringLiteral("falcon-nightly-extension.zip"));
            extension(tr("Falcon · Firefox"),
                      tr("解压后打开 about:debugging#/runtime/this-firefox，点击“临时载入附加组件”，选择 manifest.json。重启 Firefox 后需重新载入。"),
                      QStringLiteral("falcon-nightly-extension-firefox.zip"));
        } else {
            for (const auto& preset : presets_) {
                if ((preset.category == "s3") != (tab == ObjectStorage)) continue;
                const auto name = QString::fromStdString(preset.display_name);
                const auto description = QString::fromStdString(preset.description);
                if ((name + description).contains(query, Qt::CaseInsensitive))
                    add_row(name, description, QString::fromStdString(preset.id));
            }
        }
        if (!rows_->count()) {
            rows_->addStretch();
            rows_->addWidget(ui::label(query.isEmpty() && tab == ThirdParty
                                           ? tr("本机暂无已加载的第三方插件，已加载的插件会出现在「已安装」标签页")
                                           : tr("没有匹配的结果"),
                                       this, "emptyStateBody"), 0, Qt::AlignCenter);
        }
        rows_->addStretch();
        scroll_->verticalScrollBar()->setValue(0);
    }

    void add_row(const QString& name, const QString& description, const QString& id,
                 const QUrl& download = {}, const QString& badge = {})
    {
        // 功能开关同款：单卡片承载全部行，行间 1px 分隔线；
        // 标题+小字说明在左，操作（开关/按钮）靠右
        if (!list_card_) {
            list_card_ = new QFrame;
            list_card_->setObjectName("searchFilterCard");
            list_layout_ = new QVBoxLayout(list_card_);
            list_layout_->setContentsMargins(18, 6, 18, 6);
            list_layout_->setSpacing(0);
            rows_->addWidget(list_card_);
        }
        if (list_layout_->count() > 0) {
            list_layout_->addSpacing(12);
            auto* sep = new QFrame(list_card_);
            sep->setObjectName("settingsRowSeparator");
            sep->setFixedHeight(1);
            list_layout_->addWidget(sep);
            list_layout_->addSpacing(12);
        }
        auto* row_widget = new QWidget(list_card_);
        auto* row = new QHBoxLayout(row_widget);
        row->setContentsMargins(0, 6, 0, 6);
        row->setSpacing(14);
        auto* mark = ui::label({}, row_widget);
        const auto icon = !download.isEmpty() ? icons::Id::Globe
                        : id.isEmpty() ? icons::Id::LayoutGrid : icons::Id::Cloud;
        mark->setPixmap(icons::themed(icon, icons::ColorRole::Accent).pixmap(24, 24));
        row->addWidget(mark, 0, Qt::AlignTop);
        auto* labels = new QVBoxLayout;
        labels->setSpacing(4);
        auto* title_row = new QHBoxLayout;
        title_row->setSpacing(8);
        title_row->addWidget(ui::label(name, row_widget, "sectionTitle"));
        if (!badge.isEmpty()) {
            // Source capsule, the prototype's <span class="tag info"> chip.
            auto* chip = ui::label(badge, row_widget, "pluginTag");
            chip->setProperty("tagRole",
                               badge == tr("内置") ? "info"
                               : badge == tr("官方") ? "accent" : "default");
            title_row->addWidget(chip);
        }
        title_row->addStretch();
        labels->addLayout(title_row);
        auto* info = ui::label(description, row_widget, "emptyStateBody");
        info->setWordWrap(true);
        labels->addWidget(info);
        row->addLayout(labels, 1);
        if (!badge.isEmpty()) {
            // 已安装列表：启停开关。引擎尚无停用/卸载接口——内置组件不可
            // 停用，第三方插件的启停待引擎接口落地后开放（qt-parity 遗留项）
            auto* sw = new ui::SwitchButton(row_widget);
            sw->setChecked(true);
            sw->setEnabled(false);
            sw->setToolTip(badge == tr("内置")
                               ? tr("内置组件，不可停用")
                               : tr("引擎暂不支持停用插件（待引擎接口）"));
            sw->setAccessibleName(tr("启用 %1").arg(name));
            row->addWidget(sw, 0, Qt::AlignVCenter);
        } else if (!download.isEmpty()) {
            auto* button = ui::button(tr("下载 Nightly ZIP"), row_widget);
            button->setToolTip(download.toDisplayString());
            button->setAccessibleName(tr("下载 %1 扩展").arg(name));
            connect(button, &QPushButton::clicked, this, [this, download] {
                if (!QDesktopServices::openUrl(download))
                    QMessageBox::warning(this, tr("无法打开浏览器"),
                                         tr("请复制链接到浏览器下载：%1").arg(download.toDisplayString()));
            });
            row->addWidget(button);
        } else if (!id.isEmpty()) {
            auto* button = ui::button(tr("配置"), row_widget);
            connect(button, &QPushButton::clicked, this, [this, id] { configure_(id); });
            row->addWidget(button);
        }
        list_layout_->addWidget(row_widget);
    }

    /// Signed-index install entry: one action row at the top of the
    /// ThirdParty tab. The per-plugin permission dialog runs inside the
    /// updater gate, so denial blocks only that plugin.
    void add_install_action_row()
    {
        auto* card = new QFrame;
        card->setObjectName("searchFilterCard");
        auto* layout = new QHBoxLayout(card);
        layout->setContentsMargins(18, 10, 18, 10);
        layout->setSpacing(14);
        auto* labels = new QVBoxLayout;
        labels->setSpacing(4);
        labels->addWidget(ui::label(tr("从签名索引安装"), card, "sectionTitle"));
        auto* info = ui::label(
            tr("选择经过发布者签名的插件索引文件；每个插件的权限需逐一允许。重启后生效。"),
            card, "emptyStateBody");
        info->setWordWrap(true);
        labels->addWidget(info);
        layout->addLayout(labels, 1);
        auto* button = ui::button(tr("选择索引文件…"), card);
        button->setObjectName("installFromIndexButton");
        button->setAccessibleName(tr("从签名索引安装插件"));
        connect(button, &QPushButton::clicked, this,
                &PluginMarket::install_from_index_file);
        layout->addWidget(button, 0, Qt::AlignVCenter);
        rows_->addWidget(card);
    }

    void install_from_index_file()
    {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("选择签名插件索引"), QString(),
            tr("Falcon 插件索引 (*.json)"));
        if (path.isEmpty()) return;

        const QString app_dir = QCoreApplication::applicationDirPath();
        const std::string plugins_dir =
            (app_dir + QStringLiteral("/falcon/plugins")).toStdString();
        const std::string quarantine = plugins_dir + "/.quarantine";

        MarketInstallService service(plugins_dir, quarantine);
        falcon::drives::MarketPermissionStore store(
            service.permission_store_path());

        auto gate = [this, &store](
                        const falcon::drives::MarketPluginEntry& entry,
                        const std::string& publisher_id) {
            std::vector<std::string> permissions;
            permissions.reserve(entry.permissions.size());
            for (const auto& perm : entry.permissions) {
                permissions.push_back(perm.name);
            }
            if (store.approved(entry.name, publisher_id, permissions)) {
                return true;
            }
            PluginPermissionDialog dialog(
                QString::fromStdString(entry.name),
                QString::fromStdString(entry.version),
                QString::fromStdString(publisher_id),
                permissions, &store, this);
            return dialog.exec() == QDialog::Accepted;
        };

        const MarketInstallOutcome outcome =
            service.install_from_index(path.toStdString(), gate);

        if (!outcome.index_verified) {
            QMessageBox::warning(
                this, tr("索引不可用"),
                tr("签名索引验证失败（%1）。未安装任何插件。")
                    .arg(QString::fromStdString(outcome.status)));
            return;
        }
        if (outcome.failures.empty()) {
            QMessageBox::information(
                this, tr("安装完成"),
                tr("已安装 %1 个插件，重启应用后生效。")
                    .arg(outcome.installed_paths.size()));
        } else {
            QStringList lines;
            for (const auto& failure : outcome.failures) {
                lines << QString::fromStdString(failure);
            }
            QMessageBox::warning(
                this, tr("部分安装"),
                tr("已安装 %1 个插件，以下插件被拒绝或失败：\n%2")
                    .arg(outcome.installed_paths.size())
                    .arg(lines.join(QLatin1Char('\n'))));
        }
    }

    QFrame* list_card_ = nullptr;
    QVBoxLayout* list_layout_ = nullptr;
    RemoteCatalogPage* remote_catalog_page_ = nullptr;
    QNetworkAccessManager* network_ = nullptr;

    const std::vector<falcon::StoragePreset> presets_ = falcon::storage_presets();
    std::function<void(const QString&)> configure_;
    QVBoxLayout* rows_;
    QButtonGroup* tabs_;
    QLineEdit* search_;
    QScrollArea* scroll_;
};
} // namespace falcon::desktop
