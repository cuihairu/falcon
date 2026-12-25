#include "communication_pages.hpp"
#include "widgets/ui_components.hpp"
#include "widgets/proto_widgets.hpp"
#include "utils/icon_utils.hpp"
#include "services/local_store.hpp"

#include "services/nearby_browser.hpp"
#include "services/localsend_transfer_service.hpp"
#include <QComboBox>
#include <QDateTime>
#include <QSettings>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QCheckBox>
#include <QMenu>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QSysInfo>
#include <QTime>

namespace falcon::desktop {
namespace {
QVBoxLayout* scrolling(QBoxLayout* parent, int stretch = 1)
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
    parent->addWidget(scroll, stretch);
    return box;
}

QWidget* surface(QWidget* parent)
{
    auto* frame = new QWidget(parent);
    frame->setObjectName("searchFilterCard");
    frame->setAttribute(Qt::WA_StyledBackground);
    return frame;
}

QString display_name(const FriendUser& user)
{
    return user.nickname.isEmpty() ? user.falcon_id : user.nickname;
}
} // namespace

MessagesPage::MessagesPage(QWidget* parent) : QWidget(parent)
{
    setProperty("route", "messages");
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(24, 22, 24, 24);
    root->setSpacing(14);
    auto* header = ui::page_header(tr("消息中心"), this);
    root->addLayout(header);
    read_all_ = ui::button(tr("全部标为已读"), this);
    header->addWidget(read_all_);
    tabs_ = new QButtonGroup(this);
    root->addWidget(ui::tabs(tabs_, {tr("系统消息"), tr("好友消息")}, this), 0, Qt::AlignLeft);
    events_ = QSettings().value("desktop/systemMessages").toList();
    events_frame_ = surface(this);
    root->addWidget(events_frame_, 1);
    auto* events_layout = new QVBoxLayout(events_frame_);
    events_layout->setContentsMargins(18, 12, 18, 12);
    event_rows_ = scrolling(events_layout);
    connect(read_all_, &QPushButton::clicked, this, [this] {
        for (auto& entry : events_) {
            auto item = entry.toMap();
            item["unread"] = false;
            entry = item;
        }
        unread_.clear();
        save_events();
        refresh_list();
    });
    connect(tabs_, &QButtonGroup::idClicked, this, [this](int index) {
        if (index == 0) show_system();
        else if (signed_in_) show_friends();
        else {
            show_system();
            emit login_requested();
        }
    });
    // ui-next 好友消息：无服务器端到端同步提示条（仅好友 tab 显示）
    sync_notice_ = proto::notice(
        tr("聊天内容不经过服务器，也不在服务器保存；仅在你账号授权的设备节点间端到端同步。"),
        this);
    auto* manage_sync = ui::button(tr("管理同步设备"), sync_notice_, "sourceAction");
    connect(manage_sync, &QPushButton::clicked, this,
            [this] { emit cross_device_requested(); });
    sync_notice_->layout()->addWidget(manage_sync);
    sync_notice_->hide();
    root->addWidget(sync_notice_);
    auto* frame = friends_frame_ = surface(this);
    frame->hide();
    root->addWidget(frame, 1);
    auto* split = new QHBoxLayout(frame);
    split->setSpacing(16);
    split->setContentsMargins(14, 14, 14, 14);
    auto* sidebar = new QWidget(frame);
    sidebar->setFixedWidth(230);
    auto* left = new QVBoxLayout(sidebar);
    left->setContentsMargins(0, 0, 0, 0);
    left->setSpacing(12);
    split->addWidget(sidebar);
    search_ = ui::search_field(tr("搜索好友"), sidebar);
    left->addWidget(search_);
    contacts_ = scrolling(left);
    connect(search_, &QLineEdit::textChanged, this, &MessagesPage::refresh_list);
    auto* divider = new QFrame;
    divider->setFrameShape(QFrame::VLine);
    split->addWidget(divider);
    auto* right = new QVBoxLayout;
    split->addLayout(right, 1);
    thread_ = new QVBoxLayout;
    right->addLayout(thread_, 1);
    auto* composer = new QHBoxLayout;
    editor_ = new QPlainTextEdit;
    editor_->setPlaceholderText(tr("输入消息…"));
    editor_->setFixedHeight(72);
    composer->addWidget(editor_, 1);
    auto* send = ui::button(tr("发送"), frame, "primaryButton");
    send->setObjectName(QStringLiteral("messageSendButton"));
    composer->addWidget(send);
    right->addLayout(composer);
    right->addWidget(ui::label(tr("仅在本次会话预览，不会发送给好友。"), frame, "workspaceMeta"));
    send->setEnabled(false);
    connect(editor_, &QPlainTextEdit::textChanged, this, [this, send] {
        send->setEnabled(!current_.isEmpty() && !offline_known_.contains(current_)
                         && !editor_->toPlainText().trimmed().isEmpty());
    });
    connect(send, &QPushButton::clicked, this, [this] {
        // UIP-051: block fake sending to known offline friends (defense-in-depth against programmatic trigger)
        if (current_.isEmpty() || offline_known_.contains(current_)) return;
        history_[current_].append(Message{editor_->toPlainText().trimmed(), true, QTime::currentTime().toString("HH:mm")});
        editor_->clear();
        refresh_thread();
        refresh_list();
    });
    reset();
}

void MessagesPage::set_account_state(bool enabled, bool signed_in)
{
    signed_in_ = enabled && signed_in;
    tabs_->button(1)->setVisible(enabled);
    tabs_->button(1)->setToolTip(signed_in_ ? QString() : tr("登录后查看好友消息"));
    if (!signed_in_) show_system();
    update_unread();
}

void MessagesPage::show_system()
{
    tabs_->button(0)->setChecked(true);
    friends_frame_->hide();
    sync_notice_->hide();
    events_frame_->show();
    if (isVisible()) refresh_events();
}

void MessagesPage::show_friends()
{
    if (!signed_in_) return;
    tabs_->button(1)->setChecked(true);
    events_frame_->hide();
    friends_frame_->show();
    sync_notice_->show();
    emit friends_requested();
    if (isVisible()) unread_.remove(current_);
    refresh_list();
}

void MessagesPage::record_event(const QString& title, const QString& detail, bool error)
{
    events_.prepend(QVariantMap{{"title", title}, {"detail", detail}, {"error", error},
                                {"time", QDateTime::currentDateTimeUtc()}, {"unread", true}});
    if (events_.size() > 100) events_.removeLast();
    save_events();
}

void MessagesPage::record_download_error(const QString& name, const QString& reason)
{
    static const QRegularExpression full(
        QStringLiteral("ENOSPC|ERROR_(HANDLE_)?DISK_FULL|Windows error (39|112)\\b|disk[ -](is )?full|no space left|"
                       "(not enough|insufficient) (free )?(disk )?space|磁盘空间不足|磁盘已满|磁盘空间不够|磁盘上没有足够的空间"),
        QRegularExpression::CaseInsensitiveOption);
    if (full.match(reason).hasMatch()) {
        record_event(tr("磁盘空间不足"), tr("%1 · 请释放空间或更改下载目录后重试。").arg(name), true);
    } else {
        const bool write = reason.contains("writ", Qt::CaseInsensitive) || reason.contains("写入");
        record_event(tr("下载失败"), write ? tr("%1 · 请检查磁盘空间和目录写入权限。").arg(name)
                                           : tr("%1 · 请在下载任务中查看失败原因。").arg(name), true);
    }
}

void MessagesPage::save_events()
{
    QSettings().setValue("desktop/systemMessages", events_);
    update_unread();
    if (events_frame_->isVisible()) refresh_events();
}

void MessagesPage::update_unread()
{
    int system = 0, friends = 0;
    for (const auto& entry : events_) system += entry.toMap().value("unread").toBool();
    for (const int count : unread_) friends += count;
    tabs_->button(0)->setText(system ? tr("系统消息  %1").arg(system) : tr("系统消息"));
    tabs_->button(1)->setText(friends ? tr("好友消息  %1").arg(friends) : tr("好友消息"));
    const int total = system + (tabs_->button(1)->isHidden() ? 0 : friends);
    read_all_->setEnabled(total > 0);
    emit unread_changed(total);
}

void MessagesPage::refresh_events()
{
    ui::clear_layout(event_rows_);
    if (events_.isEmpty()) {
        event_rows_->addStretch();
        event_rows_->addWidget(ui::label(tr("暂无系统消息"), this, "emptyStateTitle"), 0, Qt::AlignCenter);
        event_rows_->addWidget(ui::label(tr("下载完成、下载失败和磁盘空间不足等通知会显示在这里。"),
                                         this, "emptyStateBody"), 0, Qt::AlignCenter);
    }
    for (int i = 0; i < events_.size(); ++i) {
        const auto item = events_.at(i).toMap();
        const bool unread = item.value("unread").toBool();
        auto* row = new QHBoxLayout;
        row->setContentsMargins(4, 6, 4, 6);
        auto* icon = ui::label({}, this);
        const bool error = item.value("error").toBool();
        icon->setPixmap(icons::themed(error ? icons::Id::AlertCircle : icons::Id::CheckCircle,
            error ? icons::ColorRole::Danger : icons::ColorRole::Success).pixmap(20, 20));
        row->addWidget(icon);
        auto* labels = new QVBoxLayout;
        labels->addWidget(ui::label(item.value("title").toString(), this, unread ? "workspaceStrong" : "bodyText"));
        auto* detail = ui::label(item.value("detail").toString(), this, "emptyStateBody");
        detail->setWordWrap(true);
        labels->addWidget(detail);
        row->addLayout(labels, 1);
        row->addWidget(ui::label(item.value("time").toDateTime().toLocalTime().toString("MM-dd HH:mm"), this, "workspaceMeta"));
        if (unread) {
            auto* read = ui::button(tr("标为已读"), this, "sourceAction");
            connect(read, &QPushButton::clicked, this, [this, i] {
                auto entry = events_.at(i).toMap();
                entry["unread"] = false;
                events_[i] = entry;
                save_events();
            });
            row->addWidget(read);
        }
        event_rows_->addLayout(row);
    }
    event_rows_->addStretch();
}

void MessagesPage::reset()
{
    current_.clear();
    offline_known_.clear();
    drafts_.clear();
    history_.clear();
    unread_.clear();
    users_.clear();
    search_->clear();
    editor_->clear();
    refresh_list();
    refresh_thread();
}

void MessagesPage::set_offline_known_ids(const QSet<QString>& ids)
{
    offline_known_ = ids;
    refresh_thread();
}

void MessagesPage::set_contacts(const QList<FriendUser>& users)
{
    users_ = users;
    for (const auto& user : users_) if (user.falcon_id == current_) {
        refresh_list();
        refresh_thread();
        return;
    }
    if (events_frame_->isVisible()) {
        current_.clear();
        refresh_list();
        refresh_thread();
    } else {
        select_contact(users_.isEmpty() ? QString() : users_.first().falcon_id);
    }
}

void MessagesPage::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (friends_frame_->isVisible()) unread_.remove(current_);
    else refresh_events();
    refresh_list();
}

void MessagesPage::select_contact(const QString& id)
{
    if (!current_.isEmpty()) drafts_[current_] = editor_->toPlainText();
    current_ = id;
    editor_->setPlainText(drafts_.value(id));
    if (isVisible()) unread_.remove(id);
    refresh_list();
    refresh_thread();
}

void MessagesPage::receive(const QString& id, const QString& text)
{
    if (id.isEmpty() || text.isEmpty()) return;
    history_[id].append(Message{text, false, QTime::currentTime().toString("HH:mm")});
    if (!friends_frame_->isVisible() || current_ != id) ++unread_[id];
    if (current_ == id) refresh_thread();
    refresh_list();
}

void MessagesPage::refresh_list()
{
    ui::clear_layout(contacts_);
    update_unread();
    for (const auto& user : users_) {
        const auto id = user.falcon_id;
        if (!(display_name(user) + id).contains(search_->text().trimmed(), Qt::CaseInsensitive)) continue;
        const auto& messages = history_[id];
        const auto preview = messages.isEmpty() ? id : messages.last().text.simplified();
        auto* line = new QHBoxLayout;
        line->addWidget(ui::file_mark(display_name(user).left(1), this, 32));
        auto* button = ui::button(display_name(user).left(16) + "\n" + fontMetrics().elidedText(preview, Qt::ElideRight, 116),
                                  this, "conversation");
        button->setCheckable(true);
        button->setChecked(id == current_);
        line->addWidget(button, 1);
        connect(button, &QPushButton::clicked, this, [this, id] { select_contact(id); });
        // Prototype thread-side: last message time sits right before the unread dot.
        auto* time_label = ui::label(messages.isEmpty() ? QString() : messages.last().time,
                                     this, "workspaceMeta");
        line->addWidget(time_label, 0, Qt::AlignRight | Qt::AlignVCenter);
        if (unread_.value(id)) {
            auto* badge = ui::label(QString::number(unread_.value(id)), this, "messageCount");
            badge->setFixedHeight(18);
            badge->setAlignment(Qt::AlignCenter);
            line->addWidget(badge, 0, Qt::AlignVCenter);
        }
        contacts_->addLayout(line);
    }
    if (!contacts_->count()) contacts_->addWidget(ui::label(tr("暂无匹配好友"), this, "workspaceMeta"));
    contacts_->addStretch();
}

void MessagesPage::refresh_thread()
{
    ui::clear_layout(thread_);
    const bool offline = !current_.isEmpty() && offline_known_.contains(current_);
    editor_->setEnabled(!current_.isEmpty() && !offline);
    editor_->setPlaceholderText(offline ? tr("好友离线，可查看历史消息") : tr("输入消息…"));
    if (current_.isEmpty()) {
        auto* empty = ui::label(tr("从左侧选择好友开始会话"), this, "workspaceEmpty");
        empty->setAlignment(Qt::AlignCenter);
        thread_->addWidget(empty);
        if (auto* send = findChild<QPushButton*>(QStringLiteral("messageSendButton"))) {
            send->setEnabled(false);
        }
        return;
    }
    auto* header = new QHBoxLayout;
    thread_->addLayout(header);
    bool matched = false;
    for (const auto& user : users_) if (user.falcon_id == current_) {
        matched = true;
        auto* avatar_button = new QPushButton(display_name(user).left(1), this);
        avatar_button->setObjectName("avatarPlate");
        avatar_button->setFixedSize(36, 36);
        avatar_button->setCursor(Qt::PointingHandCursor);
        connect(avatar_button, &QPushButton::clicked, this,
                [this] { emit profile_requested(current_); });
        header->addWidget(avatar_button);
        auto* name = new ui::ElidedLabel(display_name(user), this);
        name->setObjectName("workspaceStrong");
        header->addWidget(name, 1);
        header->addWidget(ui::label(offline ? tr("好友离线，可查看历史消息")
                                          : (user.online ? tr("在线") : tr("离线")), this, "workspaceMeta"));
    }
    if (!matched) {
        // UIP-050: fallback to current_ avatar/nickname when cloud friends have not returned, avoiding a header with buttons only
        header->addWidget(ui::file_mark(current_.left(1), this, 36));
        auto* fallback_name = new ui::ElidedLabel(current_, this);
        fallback_name->setObjectName(QStringLiteral("workspaceStrong"));
        header->addWidget(fallback_name, 1);
        header->addWidget(ui::label(offline ? tr("好友离线，可查看历史消息") : tr("离线"), this, "workspaceMeta"));
    }
    auto* transfer = ui::button(tr("发送文件"), this);
    transfer->setEnabled(!offline);
    transfer->setVisible(true);
    header->addWidget(transfer);
    connect(transfer, &QPushButton::clicked, this, [this] {
        // UIP-052: the prototype carries the open conversation into Airdrop
        // so the receiver is preselected instead of cleared.
        QString name;
        for (const auto& user : users_) {
            if (user.falcon_id == current_) {
                name = user.nickname;
                break;
            }
        }
        emit transfer_requested(current_, name);
    });
    auto* feed = scrolling(thread_);
    auto* area = qobject_cast<QScrollArea*>(thread_->itemAt(1)->widget());
    auto* bar = area->verticalScrollBar();
    connect(bar, &QScrollBar::rangeChanged, bar, [bar](int, int max) { bar->setValue(max); });
    for (const auto& entry : std::as_const(history_[current_])) {
        auto* bubble = ui::label(entry.text, this, entry.mine ? "bubbleOutgoing" : "bubbleIncoming");
        bubble->setWordWrap(true);
        bubble->setMaximumWidth(320);
        bubble->setTextInteractionFlags(Qt::TextSelectableByMouse);
        const auto align = entry.mine ? Qt::AlignRight : Qt::AlignLeft;
        feed->addWidget(bubble, 0, align);
        feed->addWidget(ui::label(entry.time, this, "workspaceMeta"), 0, align);
    }
    feed->addStretch();
    if (auto* send = findChild<QPushButton*>(QStringLiteral("messageSendButton"))) {
        send->setEnabled(!offline && !editor_->toPlainText().trimmed().isEmpty());
    }
}

NearbyPage::NearbyPage(QWidget* parent) : QWidget(parent)
{
    setProperty("route", "nearby");
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(24, 22, 24, 24);
    root->setSpacing(14);
    auto* header = ui::page_header(tr("附近设备"), this);
    root->addLayout(header);
    auto* manual = ui::button(tr("手动添加"), this);
    auto* menu = new QMenu(manual);
    menu->addAction(tr("输入配对码"), this, &NearbyPage::pair_requested);
    menu->addAction(tr("添加存储节点"), this, &NearbyPage::add_node_requested);
    manual->setMenu(menu);
    header->addWidget(manual);
    auto* reload = ui::button(tr("刷新"), this, "primaryButton");
    reload->setObjectName("nearbyReloadButton");
    reload_button_ = reload;
    browser_ = new NearbyBrowser(this);
    connect(reload, &QPushButton::clicked, this, [this] {
        reload_interfaces();
        if (browse_->isChecked()) browser_->refresh();
        refresh();
    });
    header->addWidget(reload);
    auto* host = surface(this);
    auto* status = new QHBoxLayout(host);
    status->setContentsMargins(16, 14, 16, 14);
    status->addWidget(ui::file_mark("PC", host));
    auto* info = new QVBoxLayout;
    info->addWidget(ui::label(QSysInfo::machineHostName() + tr(" · 本机"), host, "workspaceStrong"));
    status_ = ui::label({}, host, "workspaceMeta");
    status_->setObjectName("nearbyStatus");
    status_->setWordWrap(true);
    info->addWidget(status_);
    status->addLayout(info, 1);
    networks_ = new QComboBox(host);
    networks_->setObjectName("workspaceCombo");
    networks_->setAccessibleName(tr("浏览网络接口"));
    networks_->setFixedWidth(156);
    status->addWidget(networks_);
    browse_ = new QCheckBox(tr("自动发现"), host);
    browse_->setObjectName("browseNearby");
    status->addWidget(browse_);
    auto* advertise = new QCheckBox(tr("允许被发现"), host);
    advertise->setEnabled(false);
    advertise->setToolTip(tr("当前仅支持浏览，不会公告本机。"));
    status->addWidget(advertise);
    connect(browser_, &NearbyBrowser::changed, this, &NearbyPage::refresh);
    connect(networks_, &QComboBox::currentIndexChanged, this, [this] {
        browse_->setChecked(false);
        browser_->stop();
    });
    connect(browse_, &QCheckBox::toggled, this, [this](bool on) {
        if (!on) browser_->stop();
        else browser_->start(QNetworkInterface::interfaceFromIndex(networks_->currentData().toInt()));
        refresh();
    });
    root->addWidget(host);
    tabs_ = new QButtonGroup(this);
    tabs_container_ = ui::tabs(tabs_, {tr("全部"), "Falcon", "LocalSend", tr("网络存储")}, this);
    tabs_container_->setObjectName("nearbyTabsContainer");
    root->addWidget(tabs_container_, 0, Qt::AlignLeft);
    connect(tabs_, &QButtonGroup::idClicked, this, &NearbyPage::refresh);
    devices_ = scrolling(root);
}

void NearbyPage::show_discovery_off_state()
{
    auto* frame = surface(this);
    devices_->addWidget(frame);
    auto* box = new QVBoxLayout(frame);
    box->setContentsMargins(16, 22, 16, 22);
    box->setSpacing(12);
    box->addWidget(ui::label(tr("自动发现已关闭"), frame, "workspaceStrong"), 0, Qt::AlignCenter);
    box->addWidget(ui::label(tr("开启后可发现同一局域网内的 Falcon 与 LocalSend 设备。"),
                             frame, "workspaceMeta"), 0, Qt::AlignCenter);
    auto* enable = ui::button(tr("开启发现"), this, "primaryButton");
    enable->setObjectName("enableDiscoveryButton");
    connect(enable, &QPushButton::clicked, this, [this] { browse_->setChecked(true); });
    box->addWidget(enable, 0, Qt::AlignCenter);
}

void NearbyPage::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    reload_interfaces();
    refresh();
}

void NearbyPage::hideEvent(QHideEvent* event)
{
    browse_->setChecked(false);
    QWidget::hideEvent(event);
}

void NearbyPage::reload_interfaces()
{
    const auto previous = networks_->currentData();
    const QSignalBlocker blocker(networks_);
    networks_->clear();
    for (const auto& net : NearbyBrowser::interfaces())
        networks_->addItem(net.humanReadableName(), net.index());
    const int index = networks_->findData(previous);
    if (index >= 0) networks_->setCurrentIndex(index);
    else browse_->setChecked(false);
    browse_->setEnabled(networks_->count() > 0);
}

void NearbyPage::set_paired_devices(const QVector<PairedDevice>& devices)
{
    paired_devices_ = devices;
    paired_devices_injected_ = true;
    refresh();
}

QVector<PairedDevice> NearbyPage::effective_paired_devices() const
{
    return paired_devices_injected_ ? paired_devices_ : LocalStore::instance().paired_devices();
}

void NearbyPage::refresh()
{
    ui::clear_layout(devices_);
    const auto found = browser_->devices();
    const auto localsend = browser_->localsend_devices();
    QList<NearbyDevice> falcon_devices;
    QList<NearbyDevice> storage_devices;
    for (const auto& item : found) {
        if (item.channel == QStringLiteral("网络存储")) storage_devices.append(item);
        else falcon_devices.append(item);
    }
    emit candidates_changed(falcon_devices);
    const auto status = browser_->status();
    if (!status.isEmpty() && !browser_->active()) {
        const QSignalBlocker blocker(browse_);
        browse_->setChecked(false);
    }
    if (browse_->isChecked())
        status_->setText(!status.isEmpty() ? status : networks_->count() ?
            tr("仅浏览所选网络，离开此页时停止发现。") : tr("无可用局域网接口，请连接后刷新。"));
    const auto devices = effective_paired_devices();
    const auto nodes = LocalStore::instance().nas_nodes();
    // Discovery off (prototype nearby.js): hide the filter tabs and disable
    // refresh; the enable-in-place card only replaces an actually empty list,
    // so injected or ledger rows still render.
    const bool has_content = !devices.isEmpty() || !nodes.isEmpty()
        || !falcon_devices.isEmpty() || !storage_devices.isEmpty()
        || !localsend.isEmpty();
    if (!browse_->isChecked()) {
        status_->setText(tr("自动发现已关闭"));
        tabs_container_->setVisible(false);
        reload_button_->setEnabled(false);
        if (!has_content) {
            show_discovery_off_state();
            return;
        }
    } else {
        tabs_container_->setVisible(true);
        reload_button_->setEnabled(true);
    }
    const int selected = tabs_->checkedId();
    const QStringList labels{tr("全部"), "Falcon", "LocalSend", tr("网络存储")};
    const QList<int> counts{int(devices.size() + nodes.size() + falcon_devices.size() + storage_devices.size() + localsend.size()),
                            int(devices.size() + falcon_devices.size()), int(localsend.size()),
                            int(nodes.size() + storage_devices.size())};
    for (int i = 0; i < labels.size(); ++i) tabs_->button(i)->setText(labels[i] + "  " + QString::number(counts[i]));
    const auto group = [this](const QString& title, int count) {
        auto* frame = surface(this);
        devices_->addWidget(frame);
        auto* box = new QVBoxLayout(frame);
        box->setContentsMargins(16, 14, 16, 14);
        box->setSpacing(12);
        box->addWidget(ui::label(tr("%1 · %2").arg(title).arg(count), frame, "workspaceMeta"));
        return box;
    };
    const auto row = [this](QVBoxLayout* box, const QString& name, const QString& protocol,
                            bool storage, const QString& device_id = QString()) {
        auto* line = new QHBoxLayout;
        line->addWidget(ui::file_mark(storage ? "NAS" : "PC", this));
        auto* title = new QVBoxLayout;
        auto* label = new ui::ElidedLabel(name, this);
        label->setObjectName("workspaceStrong");
        title->addWidget(label);
        title->addWidget(ui::label(protocol, this, "workspaceMeta"));
        line->addLayout(title, 1);
        auto* button = ui::button(storage ? tr("查看存储") : tr("发送文件"), this);
        button->setVisible(true);
        if (storage) {
            connect(button, &QPushButton::clicked, this, &NearbyPage::storage_requested);
        } else {
            // UIP-035: paired row Send file carries device_id to preselect target
            button->setProperty("peerDeviceId", device_id);
            connect(button, &QPushButton::clicked, this, [this, device_id]() {
                emit transfer_to_requested(device_id);
            });
        }
        line->addWidget(button);
        box->addLayout(line);
    };
    if ((selected == 0 || selected == 1) && !devices.isEmpty()) {
        auto* box = group(tr("已配对"), devices.size());
        for (const auto& item : devices) row(box, item.name, item.platform + " · Falcon", false, item.id);
    }
    if ((selected == 0 || selected == 1) && !falcon_devices.isEmpty()) {
        auto* box = group(tr("新发现"), falcon_devices.size());
        for (const auto& item : falcon_devices) {
            auto* line = new QHBoxLayout;
            line->addWidget(ui::file_mark("LAN", this));
            auto* text = new QVBoxLayout;
            auto* title = new ui::ElidedLabel(item.name.isEmpty() ? tr("Falcon 设备") : item.name, this);
            title->setObjectName("workspaceStrong");
            text->addWidget(title);
            auto* description = new ui::ElidedLabel((item.platform.isEmpty() ? "Falcon" : item.platform)
                                                    + " · " + item.addresses.join("  "), this);
            description->setObjectName("workspaceMeta");
            text->addWidget(description);
            line->addLayout(text, 1);
            if (item.compatible) {
                // UIP-035: unpaired compatible row provides Pair entry carrying endpoint
                const QString address = item.addresses.value(0);
                auto* pair_btn = ui::button(tr("配对"), this);
                pair_btn->setProperty("pairEndpoint", address);
                pair_btn->setVisible(true);
                connect(pair_btn, &QPushButton::clicked, this, [this, address]() {
                    emit pair_endpoint_requested(address);
                });
                line->addWidget(pair_btn);
            } else {
                line->addWidget(ui::label(tr("版本不支持"), this, "workspaceMeta"));
            }
            box->addLayout(line);
        }
    }
    if ((selected == 0 || selected == 3) && !storage_devices.isEmpty()) {
        auto* box = group(tr("发现的存储"), storage_devices.size());
        for (const auto& item : storage_devices) {
            auto* line = new QHBoxLayout;
            line->addWidget(ui::file_mark("NAS", this));
            auto* text = new QVBoxLayout;
            auto* title = new ui::ElidedLabel(item.name.isEmpty() ? tr("网络存储") : item.name, this);
            title->setObjectName("workspaceStrong");
            text->addWidget(title);
            text->addWidget(ui::label(item.addresses.join("  ") + tr(" · 尚未认证"), this, "workspaceMeta"));
            line->addLayout(text, 1);
            auto* button = ui::button(tr("验证并添加"), this);
            connect(button, &QPushButton::clicked, this,
                    [this, item] { emit storage_candidate_requested(item); });
            line->addWidget(button);
            box->addLayout(line);
        }
    }
    if ((selected == 0 || selected == 3) && !nodes.isEmpty()) {
        auto* box = group(tr("网络存储"), nodes.size());
        for (const auto& item : nodes) row(box, item.name, item.protocol, true);
    }
    if ((selected == 0 || selected == 2) && !localsend.isEmpty()) {
        auto* box = group(tr("LocalSend 候选"), localsend.size());
        for (const auto& item : localsend) {
            auto* line = new QHBoxLayout;
            line->addWidget(ui::file_mark("LAN", this));
            auto* text = new QVBoxLayout;
            auto* title = new ui::ElidedLabel(item.name, this);
            title->setObjectName("workspaceStrong");
            text->addWidget(title);
            auto* description = new ui::ElidedLabel(
                (item.platform.isEmpty() ? tr("LocalSend") : item.platform) + " · " + item.addresses.join("  "), this);
            description->setObjectName("workspaceMeta");
            text->addWidget(description);
            line->addLayout(text, 1);
            if (item.compatible && LocalSendTransferService::supported(item)) {
                auto* button = ui::button(tr("发送文件"), this);
                connect(button, &QPushButton::clicked, this,
                        [this, item] { emit localsend_send_requested(item); });
                line->addWidget(button);
            } else {
                line->addWidget(ui::label(
                    item.compatible ? tr("HTTPS · 需证书固定") : tr("版本不支持"), this,
                    "workspaceMeta"));
            }
            box->addLayout(line);
        }
    }
    if (!devices_->count()) devices_->addWidget(ui::label(selected == 2 ? tr("尚未发现 LocalSend 设备") :
        tr("暂无设备，可通过「手动添加」配对设备或接入存储。"), this, "workspaceEmpty"));
    devices_->addStretch();
}
} // namespace falcon::desktop
