/**
 * @file social_pages.cpp
 * @brief ui-next 社交域页面实现（真实 LocalStore 数据）
 */

#include "social_pages.hpp"

#include "../services/account_client.hpp"
#include "../services/local_store.hpp"
#include "../widgets/proto_widgets.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QVector>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>

namespace falcon::desktop::proto {
namespace {

const char* kIdProperty = "falcon_item_id";

/** 资料统计条：原型 .profile-stats（border-top 分隔 + 4 列 accent 数字），
 *  从 LocalStore 取真实数量。NAS 页的 stat_card 卡片形态是另一原型区，
 *  此处不复用。 */
QWidget* profile_stats(QWidget* parent)
{
    auto* bar = new QWidget(parent);
    bar->setObjectName("profileStats");
    bar->setAttribute(Qt::WA_StyledBackground, true);
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0, 14, 0, 0);
    layout->setSpacing(10);
    const LocalStore& store = LocalStore::instance();
    struct Item { QString value; QString caption; };
    const QVector<Item> items = {
        { QString::number(store.paired_devices().size()), QObject::tr("绑定设备") },
        { QString::number(store.friends().size()), QObject::tr("好友") },
        { QString::number(store.share_groups().size()), QObject::tr("分享组") },
        { QString::number(store.share_records().size()), QObject::tr("分享记录") },
    };
    for (const Item& item : items) {
        auto* cell = new QWidget(bar);
        auto* cell_layout = new QVBoxLayout(cell);
        cell_layout->setContentsMargins(0, 0, 0, 0);
        cell_layout->setSpacing(3);
        cell_layout->setAlignment(Qt::AlignCenter);
        auto* value = new QLabel(item.value, cell);
        value->setObjectName("profileStatValue");
        cell_layout->addWidget(value);
        auto* caption = new QLabel(item.caption, cell);
        caption->setObjectName("summaryCaption");
        cell_layout->addWidget(caption);
        layout->addWidget(cell, 1);
    }
    return bar;
}

/** 资料行：头像字母 + 名字 + 说明 + 右侧控件 */
QWidget* person_row(const QString& glyph, const QString& name, const QString& desc,
                    QWidget* right, QWidget* parent, bool large = false)
{
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 8, 0, 8);
    layout->setSpacing(12);

    // 原型 .avatar：36×36 圆形 accent-soft 底 + accent 首字母（此前是
    // #summaryValue 角色的 34×34 方形字符徽标）；资料行走 .avatar.lg 60×60
    auto* avatar = new QLabel(glyph, row);
    avatar->setFixedSize(large ? 60 : 36, large ? 60 : 36);
    avatar->setAlignment(Qt::AlignCenter);
    avatar->setObjectName("avatarPlate");
    if (large) {
        avatar->setProperty("avatarLg", true);
    }
    avatar->setAttribute(Qt::WA_StyledBackground, true);
    layout->addWidget(avatar);

    auto* text = new QVBoxLayout();
    text->setSpacing(2);
    auto* name_label = new QLabel(name, row);
    name_label->setObjectName("sectionLabel");
    text->addWidget(name_label);
    auto* desc_label = new QLabel(desc, row);
    desc_label->setObjectName("summaryCaption");
    text->addWidget(desc_label);
    layout->addLayout(text, 1);
    if (right) {
        layout->addWidget(right, 0, Qt::AlignRight);
    }
    return row;
}

/** 关系能力入口行 */
QWidget* link_row(const QString& title, const QString& desc,
                  const QString& button_text, QObject* receiver, const char* member,
                  QWidget* parent)
{
    auto* row = new QWidget(parent);
    auto* button = new QPushButton(button_text, row);
    button->setObjectName("toolButton");
    QObject::connect(button, SIGNAL(clicked()), receiver, member);
    return setting_row(title, desc, button, parent);
}

/** 原型 .avatar 首字母：取名字首字符大写，空名回落「?」 */
QString avatar_letter(const QString& name)
{
    return name.isEmpty() ? QStringLiteral("?") : name.left(1).toUpper();
}

/** 分享组卡：原型 .group-card（g-ico 图标盘 + g-head + 成员 chips + g-foot）。
 *  原型每卡的「共享：…」范围文本无生产字段（差异 36），g-foot 只挂生产自有
 *  本地 CRUD「删除组」（danger 小钮，同好友页删除例）。 */
QWidget* group_card(const ShareGroup& group, QObject* receiver, const char* remove_slot,
                    QWidget* parent)
{
    auto* card = section_card(QString(), parent, 14);
    auto* layout = qobject_cast<QVBoxLayout*>(card->layout());
    layout->setSpacing(0);

    // g-head：36×36 accent-soft 图标盘（.g-ico，users 图标）+ 名字/副行
    // + 「活跃」tag.ok 徽标
    auto* head = new QWidget(card);
    auto* head_layout = new QHBoxLayout(head);
    head_layout->setContentsMargins(0, 0, 0, 0);
    head_layout->setSpacing(10);
    auto* icon_box = new QLabel(head);
    icon_box->setObjectName("nodeIconBox");
    icon_box->setAttribute(Qt::WA_StyledBackground, true);
    icon_box->setFixedSize(36, 36);
    icon_box->setAlignment(Qt::AlignCenter);
    auto* icon_glyph = new QLabel(icon_box);
    icon_glyph->setPixmap(icons::themed(icons::Id::Users, icons::ColorRole::Accent)
                              .pixmap(QSize(18, 18)));
    icon_glyph->setFixedSize(18, 18);
    icon_glyph->setAlignment(Qt::AlignCenter);
    {
        auto* icon_layout = new QHBoxLayout(icon_box);
        icon_layout->setContentsMargins(0, 0, 0, 0);
        icon_layout->addWidget(icon_glyph);
    }
    head_layout->addWidget(icon_box);
    auto* text = new QVBoxLayout();
    text->setSpacing(2);
    auto* name_label = new QLabel(group.name, head);
    name_label->setObjectName("sectionLabel");
    QFont bold = name_label->font();
    bold.setBold(true);
    name_label->setFont(bold);
    text->addWidget(name_label);
    auto* sub_label = new QLabel(
        QObject::tr("%1 名成员 · %2 台设备").arg(group.members.size()).arg(group.device_count),
        head);
    sub_label->setObjectName("summaryCaption");
    text->addWidget(sub_label);
    head_layout->addLayout(text, 1);
    auto* active = new QLabel(QObject::tr("活跃"), head);
    active->setObjectName("nodeTag");
    active->setProperty("tagRole", QStringLiteral("ok"));
    head_layout->addWidget(active, 0, Qt::AlignTop);
    layout->addWidget(head);

    // g-members：成员 chips（.chip 胶囊：hover-bg 底 + divider 描边）
    if (!group.members.isEmpty()) {
        auto* members_row = new QWidget(card);
        auto* members_layout = new QHBoxLayout(members_row);
        members_layout->setContentsMargins(0, 12, 0, 12);
        members_layout->setSpacing(6);
        for (const QString& member : group.members) {
            auto* chip = new QLabel(member, members_row);
            chip->setObjectName("memberChip");
            members_layout->addWidget(chip);
        }
        members_layout->addStretch(1);
        layout->addWidget(members_row);
    }

    // g-foot：右端「删除组」.btn.ghost.danger 形态（.btn.sm 描边小钮同位）
    auto* foot = new QWidget(card);
    auto* foot_layout = new QHBoxLayout(foot);
    foot_layout->setContentsMargins(0, 0, 0, 0);
    foot_layout->setSpacing(8);
    foot_layout->addStretch(1);
    auto* remove = new QPushButton(QObject::tr("删除组"), foot);
    remove->setObjectName("smButton");
    remove->setProperty("dangerRole", true);
    remove->setProperty(kIdProperty, group.id);
    QObject::connect(remove, SIGNAL(clicked()), receiver, remove_slot);
    foot_layout->addWidget(remove);
    layout->addWidget(foot);
    return card;
}

} // namespace

// ============================================================
// 账号
// ============================================================
AccountPage::AccountPage(QWidget* parent)
    : ProtoPage(parent)
{
    refresh();
}

void AccountPage::refresh()
{
    const LocalProfile profile = LocalStore::instance().profile();
    set_header(tr("账号"),
               tr("账号是「人」的域：身份、好友、分享组都归在这里，与「跨设备与节点」的物正交。"),
               profile.logged_in ? tr("已登录") : tr("本地模式"));
    clear_content();
    build_content();
}

void AccountPage::build_content()
{
    const LocalProfile profile = LocalStore::instance().profile();
    auto* content = content_layout();

    content->addWidget(notice(
        profile.logged_in
            ? tr("已登录 %1（本地会话）。设备与关系数据保存在本机；云端同步需后端接入。").arg(profile.phone)
            : tr("第一期不依赖账号：设备间靠匹配码建立可信连接。"
                 "当前为本地模式，资料保存在本机；云端同步需后端接入。"),
        this));

    auto* profile_card = section_card(QString(), this);
    auto* profile_layout = qobject_cast<QVBoxLayout*>(profile_card->layout());
    // 原型 .btn.sm 编辑资料
    auto* edit = new QPushButton(tr("编辑资料"), profile_card);
    edit->setObjectName("smButton");
    connect(edit, &QPushButton::clicked, this, &AccountPage::on_edit_profile);
    profile_layout->addWidget(person_row(avatar_letter(profile.nickname), profile.nickname,
                                         profile.logged_in
                                             ? tr("ID: %1 · 手机号登录").arg(profile.id)
                                             : tr("ID: %1 · 本地模式").arg(profile.id),
                                         edit, profile_card, /*large=*/true));
    profile_layout->addWidget(profile_stats(profile_card));
    content->addWidget(profile_card);

    // 原型节头两行：h3「账号安全」+ tiny 副行「登录方式与可信设备管理」
    auto* security = section_card(tr("账号安全"), this);
    auto* security_layout = qobject_cast<QVBoxLayout*>(security->layout());
    auto* security_caption = new QLabel(tr("登录方式与可信设备管理"), security);
    security_caption->setObjectName("summaryCaption");
    security_caption->setWordWrap(true);
    security_layout->addWidget(security_caption);
    auto* manage = new QPushButton(profile.logged_in ? tr("退出") : tr("登录"), security);
    manage->setObjectName("toolButton");
    connect(manage, &QPushButton::clicked, this,
            profile.logged_in ? &AccountPage::on_logout : &AccountPage::on_login);
    security_layout->addWidget(setting_row(tr("登录方式"),
                                           profile.logged_in ? tr("手机号 %1").arg(profile.phone) : tr("未登录（本地模式）"),
                                           manage, security));
    auto* view = new QPushButton(tr("查看"), security);
    view->setObjectName("toolButton");
    connect(view, &QPushButton::clicked, this, &AccountPage::on_friends);
    security_layout->addWidget(setting_row(tr("设备管理"),
                                           tr("%1 台设备已配对 · 移除后需重新配对")
                                               .arg(LocalStore::instance().paired_devices().size()),
                                           view, security));
    auto* two_factor = new QCheckBox(security);
    two_factor->setEnabled(false);
    security_layout->addWidget(setting_row(tr("两步验证"), tr("需账号后端接入后启用"), two_factor, security));
    content->addWidget(security);

    // 账号服务在场且已登录：云端可信设备节（待确认 / 已绑定）
    if (QWidget* devices = build_device_section()) {
        content->addWidget(devices);
    }

    // 原型 .flow 两段内容步（阶段 N accent 粗体 + 副行灰小字）+ 尾注
    auto* path = section_card(tr("演进路径"), this);
    auto* path_layout = qobject_cast<QVBoxLayout*>(path->layout());
    path_layout->addWidget(flow_steps_titled(
        QStringList() << tr("阶段 1") << tr("阶段 2") << tr("阶段 3"),
        QStringList() << tr("设备配对") << tr("账号 + 好友") << tr("分享组 + 云同步"),
        QStringList() << tr("匹配码 · 无账号") << tr("身份与可信联系人") << tr("人与设备组成共享域"),
        path));
    auto* path_footer = new QLabel(
        tr("跨设备与节点（物）和账号与分享（人）是正交的两域；分享组是连接点，"
           "同一套匹配码底层（syncbond）服务于两种关系。"), path);
    path_footer->setObjectName("summaryCaption");
    path_footer->setWordWrap(true);
    path_layout->addWidget(path_footer);
    content->addWidget(path);

    // 原型节头「关系能力（后续阶段）」是 roadmap 口径；生产好友/分享组/
    // 分享记录已是本机真实页面，标题取生产真值，形态仍是两行
    auto* relations = section_card(tr("关系能力"), this);
    auto* relations_layout = qobject_cast<QVBoxLayout*>(relations->layout());
    auto* relations_caption = new QLabel(tr("本机数据可用"), relations);
    relations_caption->setObjectName("summaryCaption");
    relations_caption->setWordWrap(true);
    relations_layout->addWidget(relations_caption);
    relations_layout->addWidget(link_row(tr("好友"), tr("用匹配码添加可信联系人，管理好友请求"),
                                         tr("查看"), this, SLOT(on_friends()), relations));
    relations_layout->addWidget(link_row(tr("分享组"), tr("把我的设备与好友的设备编入同一共享域"),
                                         tr("查看"), this, SLOT(on_share_groups()), relations));
    relations_layout->addWidget(link_row(tr("分享记录"), tr("追溯每一次隔空传送与分组分享"),
                                         tr("查看"), this, SLOT(on_share_records()), relations));
    content->addWidget(relations);
}

void AccountPage::on_edit_profile() { emit edit_profile_requested(); }
void AccountPage::on_friends() { emit friends_requested(); }
void AccountPage::on_share_groups() { emit share_groups_requested(); }
void AccountPage::on_share_records() { emit share_records_requested(); }
void AccountPage::on_login() { emit login_requested(); }

void AccountPage::on_logout()
{
    if (account_client_ != nullptr) {
        // 走账号服务登出（服务端撤销令牌）；本地清理由客户端负责
        account_client_->logout();
        return;
    }
    LocalStore::instance().logout();
    refresh();
}

void AccountPage::set_account_client(falcon::desktop::AccountClient* client)
{
    if (account_client_ == client || client == nullptr) {
        return;
    }
    account_client_ = client;
    QObject::connect(account_client_, &falcon::desktop::AccountClient::devices_loaded,
                     this, [this](const QList<falcon::desktop::BoundDevice>& bound,
                                  const QList<falcon::desktop::PendingDevice>& pending) {
                         sync_device_lists(bound, pending);
                     });
    // 会话被撤销 / 资料更新：刷新页面态（资料卡身份、设备节可见性）
    QObject::connect(account_client_, &falcon::desktop::AccountClient::signed_out,
                     this, [this]() { refresh(); });
    QObject::connect(account_client_, &falcon::desktop::AccountClient::profile_loaded,
                     this, [this]() { refresh(); });
    refresh();
}

void AccountPage::sync_device_lists(
    const QList<falcon::desktop::BoundDevice>& bound,
    const QList<falcon::desktop::PendingDevice>& pending)
{
    bound_devices_ = bound;
    pending_devices_ = pending;
    // 已登录且拿到设备快照：确保设备节可见（重建内容）
    refresh();
}

void AccountPage::on_confirm_device()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (button == nullptr || account_client_ == nullptr) {
        return;
    }
    account_client_->confirm_device(button->property(kIdProperty).toString());
}

void AccountPage::on_revoke_device()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (button == nullptr || account_client_ == nullptr) {
        return;
    }
    account_client_->revoke_device(button->property(kIdProperty).toString());
}

QWidget* AccountPage::build_device_section()
{
    if (account_client_ == nullptr || !account_client_->is_signed_in()) {
        return nullptr;
    }

    auto* card = section_card(tr("云端可信设备"), this);
    auto* layout = qobject_cast<QVBoxLayout*>(card->layout());

    auto* caption = new QLabel(tr("账号服务端记录的登录设备：可确认新设备、解绑旧设备"), card);
    caption->setObjectName("summaryCaption");
    caption->setWordWrap(true);
    layout->addWidget(caption);

    if (pending_devices_.isEmpty() && bound_devices_.isEmpty()) {
        auto* empty = new QLabel(tr("暂无其他设备"), card);
        empty->setObjectName("summaryCaption");
        layout->addWidget(empty);
        return card;
    }

    // 待确认设备：展示配对码 + 确认按钮（UI-ACC-004 设备确认）
    for (const falcon::desktop::PendingDevice& device : pending_devices_) {
        auto* confirm = new QPushButton(tr("确认"), card);
        confirm->setObjectName("toolButton");
        confirm->setProperty(kIdProperty, device.id);
        QObject::connect(confirm, &QPushButton::clicked, this,
                         &AccountPage::on_confirm_device);
        const QString desc = device.name.isEmpty()
                                 ? tr("配对码 %1").arg(device.display_code)
                                 : tr("%1 · 配对码 %2").arg(device.name, device.display_code);
        layout->addWidget(setting_row(tr("待确认设备"), desc, confirm, card));
    }

    // 已绑定设备：名称 + 解绑按钮（UI-ACC-005 设备解绑）
    for (const falcon::desktop::BoundDevice& device : bound_devices_) {
        auto* revoke = new QPushButton(tr("解绑"), card);
        revoke->setObjectName("toolButton");
        revoke->setProperty("dangerRole", true);
        revoke->setProperty(kIdProperty, device.id);
        QObject::connect(revoke, &QPushButton::clicked, this,
                         &AccountPage::on_revoke_device);
        layout->addWidget(setting_row(device.name.isEmpty() ? tr("设备") : device.name,
                                      device.fingerprint.isEmpty()
                                          ? tr("已绑定")
                                          : device.fingerprint,
                                      revoke, card));
    }

    return card;
}

// ============================================================
// 好友
// ============================================================
FriendsPage::FriendsPage(QWidget* parent)
    : ProtoPage(parent)
{
    refresh();
}

void FriendsPage::refresh()
{
    set_header(tr("好友"),
               tr("用匹配码添加可信联系人。好友是「人」，与「我的设备」分开管理。"),
               tr("本机"));
    clear_content();
    build_content();
}

void FriendsPage::build_content()
{
    LocalStore& store = LocalStore::instance();
    auto* content = content_layout();
    if (!header_button_created_) {
        auto* add = add_header_button(tr("添加好友"), icons::Id::Plus);
        connect(add, &QPushButton::clicked, this, &FriendsPage::on_add_friend);
        header_button_created_ = true;
    }

    content->addWidget(notice(
        tr("添加好友复用同一套 6 位匹配码；好友与请求保存在本机，"
           "真正的跨设备关系同步需后端接入。"),
        this));

    const QVector<FriendRequest> requests = store.friend_requests();
    // 原型节头两行：h3 好友请求 + tiny「1 条待处理」
    auto* requests_card = section_card(tr("好友请求"), this);
    auto* requests_layout = qobject_cast<QVBoxLayout*>(requests_card->layout());
    auto* requests_caption = new QLabel(tr("%1 条待处理").arg(requests.size()), requests_card);
    requests_caption->setObjectName("summaryCaption");
    requests_layout->addWidget(requests_caption);
    if (requests.isEmpty()) {
        auto* empty = new QLabel(tr("暂无待处理请求。"), requests_card);
        empty->setObjectName("summaryCaption");
        requests_layout->addWidget(empty);
    }
    for (int i = 0; i < requests.size(); ++i) {
        const FriendRequest& request = requests.at(i);
        // 原型 .friend-row 右端：忽略 = .btn.sm、接受 = .btn.sm.primary（小号主钮）
        auto* actions = new QWidget(requests_card);
        auto* actions_layout = new QHBoxLayout(actions);
        actions_layout->setContentsMargins(0, 0, 0, 0);
        actions_layout->setSpacing(8);
        auto* reject = new QPushButton(tr("忽略"), actions);
        reject->setObjectName("smButton");
        reject->setProperty(kIdProperty, request.id);
        connect(reject, &QPushButton::clicked, this, &FriendsPage::on_reject_request);
        actions_layout->addWidget(reject);
        auto* accept = new QPushButton(tr("接受"), actions);
        accept->setObjectName("primaryButton");
        accept->setProperty("btnSm", true);
        accept->setProperty(kIdProperty, request.id);
        connect(accept, &QPushButton::clicked, this, &FriendsPage::on_accept_request);
        actions_layout->addWidget(accept);
        auto* row = person_row(avatar_letter(request.name), request.name,
                               request.message, actions, requests_card);
        // 原型 .friend-row 行间分隔线（.friend-row:last-child 无）
        if (i < requests.size() - 1) {
            row->setObjectName("friendRow");
            row->setAttribute(Qt::WA_StyledBackground, true);
        }
        requests_layout->addWidget(row);
    }
    content->addWidget(requests_card);

    const QVector<Friend> friends = store.friends();
    auto* friends_card = section_card(tr("我的好友"), this);
    auto* friends_layout = qobject_cast<QVBoxLayout*>(friends_card->layout());
    // 原型节头副行「3 人 · 好友之间可直接隔空传送，无需每次输码」
    auto* friends_caption = new QLabel(
        tr("%1 人 · 好友之间可直接隔空传送，无需每次输码").arg(friends.size()), friends_card);
    friends_caption->setObjectName("summaryCaption");
    friends_caption->setWordWrap(true);
    friends_layout->addWidget(friends_caption);
    if (friends.isEmpty()) {
        auto* empty = new QLabel(tr("暂无好友，点击右上角「添加好友」。"), friends_card);
        empty->setObjectName("summaryCaption");
        friends_layout->addWidget(empty);
    }
    for (int i = 0; i < friends.size(); ++i) {
        const Friend& friend_item = friends.at(i);
        // 原型 .friend-row 右端是 .btn.sm「传送文件」；「删除」是生产自有本地
        // CRUD（原型无此动作），并入同一行右端——原先独占一行右对齐，与原型
        // 行结构冲突。dangerRole 走 .btn.ghost.danger 形态（与 NAS 移除钮同例）
        auto* actions = new QWidget(friends_card);
        auto* actions_layout = new QHBoxLayout(actions);
        actions_layout->setContentsMargins(0, 0, 0, 0);
        actions_layout->setSpacing(8);
        auto* transfer = new QPushButton(tr("传送文件"), actions);
        transfer->setObjectName("smButton");
        transfer->setProperty(kIdProperty, friend_item.id);
        connect(transfer, &QPushButton::clicked, this, &FriendsPage::on_transfer);
        actions_layout->addWidget(transfer);
        auto* remove = new QPushButton(tr("删除"), actions);
        remove->setObjectName("smButton");
        remove->setProperty("dangerRole", true);
        remove->setProperty(kIdProperty, friend_item.id);
        connect(remove, &QPushButton::clicked, this, &FriendsPage::on_remove_friend);
        actions_layout->addWidget(remove);
        // 原型 .avatar 首字母头像；在线/离线徽标无生产数据源（差异 31）不复刻
        auto* row = person_row(avatar_letter(friend_item.name), friend_item.name,
                               tr("%1 台设备 · %2").arg(friend_item.device_count).arg(friend_item.note),
                               actions, friends_card);
        if (i < friends.size() - 1) {
            row->setObjectName("friendRow");
            row->setAttribute(Qt::WA_StyledBackground, true);
        }
        friends_layout->addWidget(row);
    }
    content->addWidget(friends_card);
}

void FriendsPage::on_add_friend() { emit pair_code_requested(); }

void FriendsPage::on_accept_request()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (button) {
        LocalStore::instance().resolve_friend_request(button->property(kIdProperty).toString(), true);
        refresh();
    }
}

void FriendsPage::on_reject_request()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (button) {
        LocalStore::instance().resolve_friend_request(button->property(kIdProperty).toString(), false);
        refresh();
    }
}

void FriendsPage::on_remove_friend()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button) {
        return;
    }
    const QString id = button->property(kIdProperty).toString();
    if (QMessageBox::question(this, tr("删除好友"), tr("确定删除该好友？"))
        == QMessageBox::Yes) {
        LocalStore::instance().remove_friend(id);
        refresh();
    }
}

void FriendsPage::on_transfer()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button) {
        return;
    }
    const QString friend_id = button->property(kIdProperty).toString();
    QString friend_name;
    for (const Friend& f : LocalStore::instance().friends()) {
        if (f.id == friend_id) {
            friend_name = f.name;
            break;
        }
    }
    const QString path = QFileDialog::getOpenFileName(this, tr("选择要传送的文件"));
    if (path.isEmpty()) {
        return;
    }
    const QFileInfo info(path);
    ShareRecord record;
    record.content = info.fileName();
    record.size = QLocale::c().formattedDataSize(info.size());
    record.target = friend_name;
    record.method = tr("好友直传");
    record.status = tr("本机演示");
    LocalStore::instance().add_share_record(record);
    QMessageBox::information(this, tr("传送文件"),
                             tr("已为 %1 生成传送记录（%2）。文件实际传输需后端接入。")
                                 .arg(friend_name, record.content));
}

// ============================================================
// 分享组
// ============================================================
ShareGroupsPage::ShareGroupsPage(QWidget* parent)
    : ProtoPage(parent)
{
    refresh();
}

void ShareGroupsPage::refresh()
{
    set_header(tr("分享组"),
               tr("把「我的设备」与「好友的设备」编入同一共享域——这是人与物的连接点。"),
               tr("本机"));
    clear_content();
    build_content();
}

void ShareGroupsPage::build_content()
{
    LocalStore& store = LocalStore::instance();
    if (!header_button_created_) {
        auto* add = add_header_button(tr("新建分享组"), icons::Id::Plus);
        connect(add, &QPushButton::clicked, this, &ShareGroupsPage::on_create_group);
        header_button_created_ = true;
    }
    auto* content = content_layout();
    content->addWidget(notice(
        tr("组内共享：文件、下载记录、词库。邀请成员用匹配码；每组有独立 key epoch，"
           "成员移除即轮换密钥。组信息保存在本机。"), this));

    const QVector<ShareGroup> groups = store.share_groups();
    auto* groups_card = section_card(tr("我的分享组"), this);
    auto* groups_layout = qobject_cast<QVBoxLayout*>(groups_card->layout());
    if (groups.isEmpty()) {
        auto* empty = new QLabel(tr("暂无分享组，点击右上角「新建分享组」。"), groups_card);
        empty->setObjectName("summaryCaption");
        groups_layout->addWidget(empty);
    }
    // 原型 .group-grid：两列卡片网格
    auto* grid = new QGridLayout();
    grid->setSpacing(12);
    for (int i = 0; i < groups.size(); ++i) {
        grid->addWidget(group_card(groups.at(i), this, SLOT(on_remove_group()), groups_card),
                        i / 2, i % 2);
    }
    groups_layout->addLayout(grid);
    content->addWidget(groups_card);

    // 原型设备区挂在首个分享组下：标题带组名（差异 37：跨源成员设备无生产字段）
    const QString devices_title =
        groups.isEmpty() ? tr("组内设备") : tr("组内设备（%1）").arg(groups.first().name);
    auto* devices = section_card(devices_title, this);
    auto* devices_layout = qobject_cast<QVBoxLayout*>(devices->layout());
    QVector<QWidget*> cards;
    for (const PairedDevice& device : store.paired_devices()) {
        cards << node_card(icons::Id::Devices, device.name, device.platform,
                           device.online ? tr("在线") : tr("离线"), device.online,
                           {}, tr("配对设备"), devices);
    }
    if (cards.isEmpty()) {
        auto* empty = new QLabel(tr("暂无配对设备。"), devices);
        empty->setObjectName("summaryCaption");
        devices_layout->addWidget(empty);
    } else {
        auto* grid = new QGridLayout();
        grid->setSpacing(12);
        for (int i = 0; i < cards.size(); ++i) {
            grid->addWidget(cards.at(i), i / 3, i % 3);
        }
        devices_layout->addLayout(grid);
    }
    content->addWidget(devices);
}

void ShareGroupsPage::on_create_group()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("新建分享组"), tr("组名称："),
                                               QLineEdit::Normal, QString(), &ok);
    if (!ok || name.trimmed().isEmpty()) {
        return;
    }
    ShareGroup group;
    group.name = name.trimmed();
    group.members << LocalStore::instance().profile().nickname;
    group.device_count = LocalStore::instance().paired_devices().size();
    LocalStore::instance().add_share_group(group);
    refresh();
}

void ShareGroupsPage::on_remove_group()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button) {
        return;
    }
    LocalStore::instance().remove_share_group(button->property(kIdProperty).toString());
    refresh();
}

// ============================================================
// 分享记录
// ============================================================
ShareRecordsPage::ShareRecordsPage(QWidget* parent)
    : ProtoPage(parent)
{
    refresh();
}

void ShareRecordsPage::refresh()
{
    set_header(tr("分享记录"),
               tr("追溯每一次隔空传送与分组分享，一次性码过期后记录仍保留。"),
               tr("本机"));
    clear_content();
    build_content();
}

void ShareRecordsPage::build_content()
{
    LocalStore& store = LocalStore::instance();
    auto* content = content_layout();
    QVector<ShareRecord> records;
    for (const ShareRecord& record : store.share_records()) {
        const bool group_share = record.method.contains(QStringLiteral("group"),
                                                         Qt::CaseInsensitive) ||
                                 record.method.contains(QStringLiteral("分组"));
        if (filter_index_ == 1 && group_share) continue;
        if (filter_index_ == 2 && !group_share) continue;
        records.append(record);
    }

    // 原型节头一行三段：h3 全部记录 + tiny 副行 + 右端 .segmented 分段选择
    // （并列分段非下拉）。原型副行「最近 30 天」是保留窗口口径，生产记录
    // 本机持续保留无窗口（18 逻辑），副行取真实条数；原型分段标签是方向轴
    // （我分享的/分享给我的），生产 ShareRecord 无方向字段（差异 38），
    // 保留生产方式轴标签。
    auto* records_card = section_card(QString(), this);
    auto* records_layout = qobject_cast<QVBoxLayout*>(records_card->layout());
    auto* head = new QWidget(records_card);
    auto* head_layout = new QHBoxLayout(head);
    head_layout->setContentsMargins(0, 0, 0, 0);
    head_layout->setSpacing(10);
    auto* head_text = new QVBoxLayout();
    head_text->setSpacing(2);
    auto* title_label = new QLabel(tr("全部记录"), head);
    title_label->setObjectName("sectionLabel");
    QFont title_font = title_label->font();
    title_font.setPointSizeF(title_font.pointSizeF() + 1.5);
    title_font.setBold(true);
    title_label->setFont(title_font);
    head_text->addWidget(title_label);
    auto* caption = new QLabel(tr("共 %1 条").arg(records.size()), head);
    caption->setObjectName("summaryCaption");
    head_text->addWidget(caption);
    head_layout->addLayout(head_text, 1);
    auto* filter = new QComboBox(head);
    filter->addItem(tr("全部记录"));
    filter->addItem(tr("单次传送"));
    filter->addItem(tr("分组分享"));
    filter->setCurrentIndex(filter_index_);
    filter->hide();  // 隐藏 model（同 discovery sort_combo_ 惯例），分段器代为呈现
    connect(filter, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &ShareRecordsPage::on_filter_changed);
    head_layout->addWidget(segmented_control(
        filter, {tr("全部"), tr("单次传送"), tr("分组分享")}, head));
    records_layout->addWidget(head);
    QStringList rows;
    for (const ShareRecord& record : records) {
        rows << record.content + QStringLiteral("\t") + record.target + QStringLiteral("\t")
             + record.method + QStringLiteral("\t") + format_timestamp(record.created_at)
             + QStringLiteral("\t") + share_status_label(record.status);
    }
    if (rows.isEmpty()) {
        rows << (filter_index_ == 2
                     ? tr("暂无分组分享记录\t—\t—\t—\t—")
                     : tr("暂无分享记录\t—\t—\t—\t—"));
    }
    records_layout->addWidget(data_table(
        QStringList() << tr("内容") << tr("对象") << tr("方式") << tr("时间") << tr("状态"),
        rows, records_card));
    auto* clear = new QPushButton(tr("清空记录"), records_card);
    clear->setObjectName("toolButton");
    connect(clear, &QPushButton::clicked, this, &ShareRecordsPage::on_clear_records);
    records_layout->addWidget(clear, 0, Qt::AlignRight);
    content->addWidget(records_card);

    content->addWidget(notice(
        tr("一次性码传送的记录只保留「发生过」与文件信息，不保留码本身；记录保存在本机。"),
        this));
}

void ShareRecordsPage::on_filter_changed(int index)
{
    filter_index_ = qBound(0, index, 2);
    refresh();
}

void ShareRecordsPage::on_clear_records()
{
    if (QMessageBox::question(this, tr("清空记录"), tr("确定清空全部分享记录？"))
        == QMessageBox::Yes) {
        LocalStore::instance().clear_share_records();
        refresh();
    }
}

} // namespace falcon::desktop::proto
