#include "lan_resources_page.hpp"

#include "services/local_store.hpp"
#include "widgets/ui_components.hpp"

#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QNetworkInterface>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QUuid>
#include <QVBoxLayout>

namespace falcon::desktop {
namespace {

QVBoxLayout* scrolling(QBoxLayout* parent)
{
    auto* scroll = new QScrollArea;
    scroll->setObjectName("gridScrollArea");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* body = new QWidget;
    auto* box = new QVBoxLayout(body);
    box->setContentsMargins(0, 0, 0, 0);
    box->setSpacing(10);
    scroll->setWidget(body);
    parent->addWidget(scroll, 1);
    return box;
}

QVBoxLayout* panel(QWidget* parent)
{
    auto* frame = new QWidget(parent);
    frame->setObjectName("searchFilterCard");
    frame->setAttribute(Qt::WA_StyledBackground);
    auto* box = new QVBoxLayout(frame);
    box->setContentsMargins(16, 14, 16, 14);
    box->setSpacing(10);
    return box;
}

void caption(QHBoxLayout* row, const QString& title, const QString& subtitle)
{
    auto* box = new QVBoxLayout;
    box->setSpacing(4);
    auto* name = new ui::ElidedLabel(title);
    name->setObjectName("workspaceStrong");
    auto* meta = new ui::ElidedLabel(subtitle);
    meta->setObjectName("workspaceMeta");
    box->addWidget(name);
    box->addWidget(meta);
    row->addLayout(box, 1);
}

template <class F>
void action(QHBoxLayout* row, const QString& title, F callback, const char* style = "quietAction")
{
    auto* button = ui::button(title, nullptr, style);
    row->addWidget(button);
    QObject::connect(button, &QPushButton::clicked, button, callback);
}

QString stable_device_id()
{
    QSettings settings;
    QString id = settings.value(QStringLiteral("desktop/lanDeviceId")).toString();
    if (id.isEmpty()) {
        id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        settings.setValue(QStringLiteral("desktop/lanDeviceId"), id);
    }
    return id;
}

LanResourceViewer current_viewer()
{
    LanResourceViewer viewer;
    viewer.device_id = stable_device_id();
    viewer.profile_id = LocalStore::instance().profile().id;
    QSettings settings;
    viewer.network_id = settings.value(QStringLiteral("desktop/lanNetworkId"),
                                       QStringLiteral("local")).toString();
    for (const auto& group : LocalStore::instance().share_groups()) {
        if (!group.active) continue;
        const bool member = group.members.contains(viewer.device_id) ||
            (!viewer.profile_id.isEmpty() && group.members.contains(viewer.profile_id));
        if (member) viewer.group_ids.append(group.id);
    }
    return viewer;
}

void fill_networks(QComboBox* combo, const QString& selected)
{
    combo->clear();
    combo->addItem(QObject::tr("本地网段"), QStringLiteral("local"));
    for (const auto& iface : QNetworkInterface::allInterfaces()) {
        if (!(iface.flags() & QNetworkInterface::IsUp)) continue;
        QString id = iface.hardwareAddress();
        if (id.isEmpty() || id == QStringLiteral("00:00:00:00:00:00")) id = iface.name();
        if (id.isEmpty()) continue;
        combo->addItem(iface.humanReadableName(), id);
    }
    const int index = combo->findData(selected);
    combo->setCurrentIndex(index >= 0 ? index : 0);
}

QStringList checked_items(const QListWidget* list)
{
    QStringList out;
    for (int i = 0; i < list->count(); ++i) {
        const auto* item = list->item(i);
        if (item->checkState() == Qt::Checked) out.append(item->data(Qt::UserRole).toString());
    }
    return out;
}

void add_check_item(QListWidget* list, const QString& label, const QString& id, bool checked)
{
    auto* item = new QListWidgetItem(label, list);
    item->setData(Qt::UserRole, id);
    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
    item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
}

} // namespace

LanResourcesPage::LanResourcesPage(QWidget* parent) : QWidget(parent)
{
    setProperty("route", QStringLiteral("lan-resources"));
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(24, 22, 24, 18);
    root->setSpacing(14);

    auto* header = ui::page_header(tr("局域网资源"), this);
    root->addLayout(header);
    networks_ = new QComboBox(this);
    networks_->setObjectName(QStringLiteral("lanNetworkCombo"));
    networks_->setAccessibleName(tr("浏览网段"));
    networks_->setFixedWidth(180);
    fill_networks(networks_, QSettings().value(QStringLiteral("desktop/lanNetworkId"),
                                               QStringLiteral("local")).toString());
    header->addWidget(networks_);
    auto* refresh_button = ui::button(tr("刷新"), this);
    header->addWidget(refresh_button);
    auto* publish_button = ui::button(tr("发布本机资源"), this, "primaryButton");
    header->addWidget(publish_button);

    viewer_ = current_viewer();
    if (networks_->currentData().toString() != viewer_.network_id) {
        viewer_.network_id = networks_->currentData().toString();
    }

    list_ = scrolling(root);
    list_->addWidget(ui::label(
        tr("仅列出明确发布、位于当前网段且当前身份有权访问的资源；远程任务控制待 NAS-014。"),
        this, "workspaceMeta"));

    connect(networks_, &QComboBox::currentIndexChanged, this, [this] {
        viewer_.network_id = networks_->currentData().toString();
        QSettings().setValue(QStringLiteral("desktop/lanNetworkId"), viewer_.network_id);
        refresh();
    });
    connect(refresh_button, &QPushButton::clicked, this, [this] {
        viewer_ = current_viewer();
        viewer_.network_id = networks_->currentData().toString();
        refresh();
    });
    connect(publish_button, &QPushButton::clicked, this, &LanResourcesPage::publish);
    refresh();
}

void LanResourcesPage::set_viewer_context(const LanResourceViewer& viewer)
{
    viewer_ = viewer;
    refresh();
}

void LanResourcesPage::refresh()
{
    if (!list_) return;
    while (list_->count() > 1) {
        auto* item = list_->takeAt(0);
        if (auto* widget = item->widget()) widget->deleteLater();
        delete item;
    }

    const auto resources = visible_lan_resources(LocalStore::instance().lan_resources(), viewer_);
    for (const auto& resource : resources) {
        auto* box = panel(this);
        list_->insertWidget(1, box->parentWidget());
        auto* row = new QHBoxLayout;
        box->addLayout(row);
        caption(row, resource.title.isEmpty() ? resource.id : resource.title,
                QStringLiteral("%1 · %2").arg(resource.network_id, resource.owner));

        if (!resource.url.isEmpty()) {
            action(row, tr("下载"), [this, resource] { emit download_requested(resource.url); },
                   "primaryButton");
        } else if (!resource.path.isEmpty() && QFileInfo::exists(resource.path)) {
            action(row, tr("打开目录"), [this, resource] { emit locate_requested(resource.path); });
        }
        const bool owned = (!viewer_.device_id.isEmpty() && resource.owner == viewer_.device_id) ||
            (!viewer_.profile_id.isEmpty() && resource.owner == viewer_.profile_id);
        if (owned) {
            action(row, tr("撤销"), [this, resource] { revoke(resource.id); });
        }
    }

    if (resources.isEmpty()) {
        auto* empty = ui::label(tr("当前网段没有可访问的资源"), this, "workspaceEmpty");
        empty->setAlignment(Qt::AlignCenter);
        empty->setMinimumHeight(96);
        list_->insertWidget(1, empty);
    }
}

void LanResourcesPage::publish()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("发布本机资源到局域网"));
    dialog.setMinimumWidth(480);
    auto* form = new QFormLayout(&dialog);

    auto* path = new QLineEdit(&dialog);
    path->setReadOnly(true);
    auto* title = new QLineEdit(&dialog);
    auto* pick = new QHBoxLayout;
    pick->addWidget(path);
    action(pick, tr("选择文件"), [&] {
        const QString picked = QFileDialog::getOpenFileName(&dialog);
        if (picked.isEmpty()) return;
        path->setText(picked);
        if (title->text().isEmpty()) title->setText(QFileInfo(picked).fileName());
    });
    form->addRow(tr("本地文件"), pick);
    form->addRow(tr("标题"), title);

    auto* network = new QLabel(networks_->currentData().toString(), &dialog);
    form->addRow(tr("发布网段"), network);

    auto* groups = new QListWidget(&dialog);
    groups->setMaximumHeight(110);
    for (const auto& group : LocalStore::instance().share_groups()) {
        if (!group.active) continue;
        const bool member = group.members.contains(viewer_.device_id) ||
            (!viewer_.profile_id.isEmpty() && group.members.contains(viewer_.profile_id));
        if (!member) continue;
        add_check_item(groups, group.name, group.id, true);
    }
    form->addRow(tr("授权分享组"), groups);

    auto* devices = new QListWidget(&dialog);
    devices->setMaximumHeight(110);
    for (const auto& device : LocalStore::instance().paired_devices()) {
        add_check_item(devices, device.name.isEmpty() ? device.id : device.name, device.id, false);
    }
    form->addRow(tr("授权设备"), devices);

    form->addRow(ui::label(tr("至少选择一个当前所在的分享组或一台已配对设备；本机路径不会自动上传。"),
                           &dialog, "workspaceMeta"));

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    auto* publish_button = buttons->addButton(tr("明确发布"), QDialogButtonBox::AcceptRole);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    const auto validate = [=] {
        publish_button->setEnabled(QFileInfo::exists(path->text()) &&
                                   !title->text().trimmed().isEmpty() &&
                                   (!checked_items(groups).isEmpty() || !checked_items(devices).isEmpty()));
    };
    connect(path, &QLineEdit::textChanged, &dialog, validate);
    connect(title, &QLineEdit::textChanged, &dialog, validate);
    connect(groups, &QListWidget::itemChanged, &dialog, validate);
    connect(devices, &QListWidget::itemChanged, &dialog, validate);
    validate();
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted) return;
    LanResource resource;
    resource.id = make_id(QStringLiteral("lan_"));
    resource.title = title->text().trimmed();
    resource.path = path->text();
    resource.owner = viewer_.device_id;
    resource.network_id = networks_->currentData().toString();
    resource.allowed_groups = checked_items(groups);
    resource.allowed_devices = checked_items(devices);
    resource.explicitly_published = true;
    resource.created_at = QDateTime::currentSecsSinceEpoch();
    if (!LocalStore::instance().upsert_lan_resource(resource)) {
        QMessageBox::warning(this, tr("发布资源"), tr("本地保存失败，资源未发布。"));
        return;
    }
    refresh();
}

void LanResourcesPage::revoke(const QString& id)
{
    if (id.isEmpty()) return;
    if (!LocalStore::instance().revoke_lan_resource(id)) return;
    refresh();
}

} // namespace falcon::desktop
