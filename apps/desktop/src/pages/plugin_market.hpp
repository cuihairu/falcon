#pragma once

#include "widgets/ui_components.hpp"
#include "utils/icon_utils.hpp"
#include <falcon/drives/plugin_loader.hpp>
#include <falcon/storage/storage_presets.hpp>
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
        search_ = ui::search_field(tr("搜索插件和存储服务"), this);
        search_->setMaximumWidth(260);
        header->addWidget(search_);
        root->addLayout(header);
        tabs_ = new QButtonGroup(this);
        root->addWidget(ui::tabs(tabs_, {tr("网盘"), tr("对象存储"), tr("第三方插件")}, this),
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
    void refresh()
    {
        ui::clear_layout(rows_);
        const auto query = search_->text().trimmed();
        const int tab = tabs_->checkedId();
        if (tab == 2) {
            for (const auto& plugin : falcon::drives::PluginLoader::instance().loaded_plugins()) {
                const QString name = QString::fromStdString(plugin);
                if (name.contains(query, Qt::CaseInsensitive)) add_row(name, tr("本机已加载"), {});
            }
        } else {
            for (const auto& preset : presets_) {
                if ((preset.category == "s3") != (tab == 1)) continue;
                const auto name = QString::fromStdString(preset.display_name);
                const auto description = QString::fromStdString(preset.description);
                if ((name + description).contains(query, Qt::CaseInsensitive))
                    add_row(name, description, QString::fromStdString(preset.id));
            }
        }
        if (!rows_->count()) {
            rows_->addStretch();
            rows_->addWidget(ui::label(query.isEmpty() && tab == 2 ? tr("本机暂无已加载的第三方插件")
                                                                    : tr("没有匹配的结果"),
                                       this, "emptyStateBody"), 0, Qt::AlignCenter);
        }
        rows_->addStretch();
        scroll_->verticalScrollBar()->setValue(0);
    }

    void add_row(const QString& name, const QString& description, const QString& id)
    {
        auto* card = new QFrame;
        card->setObjectName("searchFilterCard");
        auto* row = new QHBoxLayout(card);
        row->setContentsMargins(18, 14, 18, 14);
        row->setSpacing(14);
        auto* mark = ui::label({}, card);
        mark->setPixmap(icons::themed(id.isEmpty() ? icons::Id::LayoutGrid : icons::Id::Cloud,
                                      icons::ColorRole::Accent).pixmap(24, 24));
        row->addWidget(mark);
        auto* labels = new QVBoxLayout;
        labels->addWidget(ui::label(name, card, "sectionTitle"));
        auto* info = ui::label(description, card, "emptyStateBody");
        info->setWordWrap(true);
        labels->addWidget(info);
        row->addLayout(labels, 1);
        if (!id.isEmpty()) {
            auto* button = ui::button(tr("配置"), card);
            connect(button, &QPushButton::clicked, this, [this, id] { configure_(id); });
            row->addWidget(button);
        }
        rows_->addWidget(card);
    }

    const std::vector<falcon::StoragePreset> presets_ = falcon::storage_presets();
    std::function<void(const QString&)> configure_;
    QVBoxLayout* rows_;
    QButtonGroup* tabs_;
    QLineEdit* search_;
    QScrollArea* scroll_;
};
} // namespace falcon::desktop
