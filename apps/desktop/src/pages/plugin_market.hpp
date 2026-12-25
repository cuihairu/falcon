#pragma once

#include "widgets/ui_components.hpp"
#include "utils/icon_utils.hpp"
#include <falcon/drives/plugin_loader.hpp>
#include <falcon/storage/storage_presets.hpp>
#include <QDesktopServices>
#include <QMessageBox>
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
                                        tr("官方浏览器扩展"), tr("第三方插件")}, this),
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
    enum Tab { Installed, Drives, ObjectStorage, Browsers, ThirdParty };

    void refresh()
    {
        ui::clear_layout(rows_);
        list_card_ = nullptr;
        list_layout_ = nullptr;
        const auto query = search_->text().trimmed();
        const int tab = tabs_->checkedId();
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

    QFrame* list_card_ = nullptr;
    QVBoxLayout* list_layout_ = nullptr;

    const std::vector<falcon::StoragePreset> presets_ = falcon::storage_presets();
    std::function<void(const QString&)> configure_;
    QVBoxLayout* rows_;
    QButtonGroup* tabs_;
    QLineEdit* search_;
    QScrollArea* scroll_;
};
} // namespace falcon::desktop
