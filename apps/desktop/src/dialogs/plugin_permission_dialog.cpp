/**
 * @file plugin_permission_dialog.cpp
 * @brief Permission approval dialog implementation (PLUGIN-MARKET-001).
 */

#include "dialogs/plugin_permission_dialog.hpp"

#include <falcon/drives/market_permissions.hpp>

#include <QDialogButtonBox>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

namespace falcon::desktop {

QString PluginPermissionDialog::permission_description(const QString& name)
{
    if (name == QStringLiteral("network")) {
        return tr("访问网络（下载与上传数据）");
    }
    if (name == QStringLiteral("storage")) {
        return tr("读写本地配置与存储");
    }
    if (name == QStringLiteral("execute")) {
        return tr("执行外部程序");
    }
    if (name == QStringLiteral("notify")) {
        return tr("显示系统通知");
    }
    // Unknown capability: keep the raw name so nothing is silently granted.
    return name;
}

PluginPermissionDialog::PluginPermissionDialog(
    const QString& plugin_name, const QString& version,
    const QString& publisher_id, const std::vector<std::string>& permissions,
    falcon::drives::MarketPermissionStore* store, QWidget* parent)
    : QDialog(parent),
      plugin_name_(plugin_name.toStdString()),
      publisher_id_(publisher_id.toStdString()),
      permissions_(permissions),
      store_(store)
{
    setWindowTitle(tr("安装第三方插件"));
    setMinimumWidth(440);

    auto* layout = new QVBoxLayout(this);

    auto* title = new QLabel(plugin_name, this);
    title->setObjectName("pluginTitleLabel");
    layout->addWidget(title);

    auto* meta = new QLabel(
        tr("版本 %1 · 发布者 %2").arg(version, publisher_id), this);
    meta->setObjectName("publisherLabel");
    meta->setWordWrap(true);
    layout->addWidget(meta);

    auto* hint = new QLabel(
        permissions_.empty()
            ? tr("此插件未声明任何权限。")
            : tr("此插件声明以下权限，允许后才会安装："),
        this);
    hint->setWordWrap(true);
    layout->addWidget(hint);

    permissions_list_ = new QListWidget(this);
    permissions_list_->setObjectName("permissionsList");
    for (const std::string& permission : permissions_) {
        permissions_list_->addItem(
            permission_description(QString::fromStdString(permission)));
    }
    permissions_list_->setVisible(!permissions_.empty());
    layout->addWidget(permissions_list_);

    error_label_ = new QLabel({}, this);
    error_label_->setObjectName("errorLabel");
    error_label_->setStyleSheet(QStringLiteral("color: #d9534f;"));
    error_label_->setWordWrap(true);
    layout->addWidget(error_label_);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    approve_button_ = buttons->addButton(tr("允许并安装"),
                                         QDialogButtonBox::AcceptRole);
    approve_button_->setObjectName("approveButton");
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(approve_button_, &QPushButton::clicked,
            this, &PluginPermissionDialog::on_approve);
    layout->addWidget(buttons);
}

void PluginPermissionDialog::on_approve()
{
    if (store_ &&
        !store_->approve(plugin_name_, publisher_id_, permissions_)) {
        error_label_->setText(
            tr("无法保存授权记录（%1）。").arg(QString::fromStdString(store_->path())));
        return;
    }
    accept();
}

} // namespace falcon::desktop
