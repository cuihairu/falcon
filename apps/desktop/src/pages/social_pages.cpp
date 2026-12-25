/**
 * @file social_pages.cpp
 * @brief ui-next 社交域页面实现（真实 LocalStore 数据）
 */

#include "social_pages.hpp"

#include "../services/account_client.hpp"
#include "../services/local_store.hpp"
#include "../widgets/proto_widgets.hpp"
#include "../widgets/ui_components.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QPixmap>
#include <QStandardPaths>
#include <QTimer>
#include <QVector>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>

#include <algorithm>
#include <utility>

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
                    QWidget* right, QWidget* parent, bool large = false,
                    const QString& avatar_path = QString(),
                    const std::function<void()>& on_profile = {})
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
    if (!avatar_path.isEmpty()) {
        const QPixmap pixmap(avatar_path);
        if (!pixmap.isNull()) {
            avatar->setText(QString());
            avatar->setPixmap(pixmap.scaled(avatar->size(), Qt::KeepAspectRatioByExpanding,
                                            Qt::SmoothTransformation));
            avatar->setScaledContents(true);
        }
    }
    layout->addWidget(avatar);

    auto* text = new QVBoxLayout();
    text->setSpacing(2);
    if (on_profile) {
        // Clickable name: borderless link-style button, same 13px bold look.
        auto* name_button = new QPushButton(name, row);
        name_button->setObjectName("profileLinkButton");
        name_button->setFlat(true);
        name_button->setCursor(Qt::PointingHandCursor);
        QFont name_bold = name_button->font();
        name_bold.setBold(true);
        name_button->setFont(name_bold);
        QObject::connect(name_button, &QPushButton::clicked, name_button, on_profile);
        text->addWidget(name_button, 0, Qt::AlignLeft);
    } else {
        auto* name_label = new QLabel(name, row);
        // 差异 33:好友/成员行名称按原型 .f-info b(13px 正文色、粗体)
        name_label->setObjectName("rowLabel");
        QFont name_bold = name_label->font();
        name_bold.setBold(true);
        name_label->setFont(name_bold);
        text->addWidget(name_label);
    }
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
                    QWidget* parent,
                    const std::function<void(const QString&)>& on_member_profile = {})
{
    auto* card = section_card(QString(), parent, 14);
    auto* layout = qobject_cast<QVBoxLayout*>(card->layout());
    layout->setSpacing(0);

    // g-head：36×36 accent-soft 图标盘（.g-ico，users 图标）+ 名字/副行
    // + 「活跃」tag.ok 徽标
    auto* head = new QWidget(card);
    head->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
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
    // 差异 33:组卡名按原型 .g-head b(13px 正文色、粗体)
    name_label->setObjectName("rowLabel");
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
            auto* chip = new QPushButton(member, members_row);
            chip->setObjectName("memberChip");
            chip->setCursor(Qt::PointingHandCursor);
            members_layout->addWidget(chip);
            if (on_member_profile) {
                QObject::connect(chip, &QPushButton::clicked, chip, [member, on_member_profile] {
                    // Resolve the member to a friend id by name before handing
                    // it to the profile route (id first, name as fallback).
                    QString resolved;
                    for (const auto& friend_item : falcon::desktop::LocalStore::instance().friends()) {
                        if (friend_item.name == member) { resolved = friend_item.id; break; }
                    }
                    on_member_profile(resolved.isEmpty() ? member : resolved);
                });
            }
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
    set_header(tr("账号"), {});
    clear_content();
    build_content();
}

void AccountPage::build_content()
{
    const LocalProfile profile = LocalStore::instance().profile();
    const bool account_signed_in = account_client_ != nullptr
                                       ? account_client_->is_signed_in()
                                       : profile.logged_in;
    auto* content = content_layout();

    auto* profile_card = section_card(QString(), this);
    auto* profile_layout = qobject_cast<QVBoxLayout*>(profile_card->layout());
    // 原型 .btn.sm 编辑资料
    auto* actions = new QWidget(profile_card);
    auto* buttons = new QHBoxLayout(actions);
    buttons->setContentsMargins(0, 0, 0, 0);
    auto* home = new QPushButton(tr("我的主页"), actions);
    home->setObjectName("smButton");
    connect(home, &QPushButton::clicked, this, &AccountPage::home_requested);
    buttons->addWidget(home);
    auto* edit = new QPushButton(tr("编辑资料"), actions);
    buttons->addWidget(edit);
    edit->setObjectName("smButton");
    connect(edit, &QPushButton::clicked, this, &AccountPage::on_edit_profile);
    const falcon::desktop::AccountIdentity cloud_identity =
        account_client_ != nullptr && account_signed_in
            ? account_client_->identity()
            : falcon::desktop::AccountIdentity{};
    const QString displayed_name = account_client_ != nullptr && account_signed_in
                                       ? (cloud_identity.nickname.isEmpty()
                                              ? profile.nickname
                                              : cloud_identity.nickname)
                                       : profile.nickname;
    const QString displayed_id = account_client_ != nullptr && account_signed_in
                                     ? cloud_identity.falcon_id
                                     : profile.id;
    const QString profile_desc = account_client_ != nullptr && account_signed_in
                                     ? tr("ID: %1 · 邮箱登录").arg(displayed_id)
                                     : profile.logged_in
                                           ? tr("ID: %1 · 手机号登录").arg(displayed_id)
                                           : tr("ID: %1 · 本地模式").arg(displayed_id);
    profile_layout->addWidget(person_row(avatar_letter(displayed_name), displayed_name,
                                         profile_desc, actions, profile_card, true,
                                         cloud_avatar_path_));
    profile_layout->addWidget(profile_stats(profile_card));
    content->addWidget(profile_card);

    // 原型节头两行：h3「账号安全」+ tiny 副行「登录方式与可信设备管理」
    auto* security = section_card(tr("账号安全"), this);
    auto* security_layout = qobject_cast<QVBoxLayout*>(security->layout());
    auto* security_caption = new QLabel(tr("登录方式与可信设备管理"), security);
    security_caption->setObjectName("summaryCaption");
    security_caption->setWordWrap(true);
    security_layout->addWidget(security_caption);
    auto* manage = new QPushButton(account_signed_in ? tr("退出") : tr("登录"), security);
    manage->setObjectName("toolButton");
    connect(manage, &QPushButton::clicked, this,
            account_signed_in ? &AccountPage::on_logout : &AccountPage::on_login);
    const QString login_method = account_client_ != nullptr && account_signed_in
                                     ? tr("邮箱 %1").arg(account_client_->identity().email)
                                     : (profile.logged_in
                                            ? tr("手机号 %1").arg(profile.phone)
                                            : tr("未登录（本地模式）"));
    security_layout->addWidget(setting_row(tr("登录方式"),
                                           login_method,
                                           manage, security));
    if (account_client_ != nullptr && account_signed_in) {
        auto* change_email = new QPushButton(tr("更换邮箱"), security);
        change_email->setObjectName("changeAccountEmailButton");
        connect(change_email, &QPushButton::clicked, this,
                &AccountPage::change_email_requested);
        security_layout->addWidget(setting_row(tr("绑定邮箱"),
                                               account_client_->identity().email,
                                               change_email, security));
    }
    auto* view = new QPushButton(tr("查看"), security);
    view->setObjectName("toolButton");
    view->setProperty("deviceManageView", true);
    // UIP-048: with a sessions card on this page scroll to it; when signed out/no sessions area emit explicit signal for MainWindow to switch to devices area
    connect(view, &QPushButton::clicked, this, [this]() {
        if (auto* card = findChild<QWidget*>(QStringLiteral("accountSessionsCard"))) {
            for (QWidget* p = card->parentWidget(); p; p = p->parentWidget()) {
                if (auto* sa = qobject_cast<QScrollArea*>(p)) {
                    sa->ensureWidgetVisible(card, 0, 60);
                    break;
                }
            }
            card->setProperty("scrollTargetRequested", true);
            card->setFocus(Qt::OtherFocusReason);
        } else {
            emit device_management_requested();
        }
    });
    const bool dev_signed_in = account_client_ && account_client_->is_signed_in();
    const QString device_sub = dev_signed_in
        ? tr("%1 个登录会话 · 可注销其他会话").arg(sessions_.size())
        : tr("%1 台设备已配对 · 移除后需重新配对").arg(LocalStore::instance().paired_devices().size());
    security_layout->addWidget(setting_row(tr("登录设备管理"), device_sub, view, security));
    auto* two_factor = new ui::SwitchButton(security);
    two_factor->setEnabled(false);
    security_layout->addWidget(setting_row(tr("两步验证"), tr("需账号后端接入后启用"), two_factor, security));
    content->addWidget(security);

    // 账号服务在场且已登录：云端可信设备节（待确认 / 已绑定）
    if (QWidget* devices = build_device_section()) {
        content->addWidget(devices);
    }
    if (QWidget* sessions = build_sessions_section()) {
        content->addWidget(sessions);
    }

    auto* relations = section_card(tr("本机联系人与分享"), this);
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

void AccountPage::on_revoke_session()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (button == nullptr || account_client_ == nullptr) {
        return;
    }
    const QString session_id = button->property(kIdProperty).toString();
    if (!session_id.isEmpty()) {
        sessions_loading_ = true;
        sessions_error_.clear();
        for (auto* revoke : findChildren<QPushButton*>(
                 QStringLiteral("revokeSessionButton"))) {
            revoke->setEnabled(false);
        }
        button->setText(tr("正在注销…"));
        account_client_->revoke_session(session_id);
    }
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
    QObject::connect(account_client_, &falcon::desktop::AccountClient::sessions_loaded,
                     this, [this](const QList<falcon::desktop::AccountSession>& sessions) {
                         sessions_ = sessions;
                         sessions_loading_ = false;
                         sessions_error_.clear();
                         refresh();
                     });
    QObject::connect(account_client_, &falcon::desktop::AccountClient::sessions_failed,
                     this, [this](const QString&, const QString& message) {
                         sessions_loading_ = false;
                         sessions_error_ = message;
                         refresh();
                     });
    QObject::connect(account_client_, &falcon::desktop::AccountClient::signed_in,
                     this, [this](const falcon::desktop::AccountIdentity&) {
                         sessions_loading_ = true;
                         sessions_error_.clear();
                         refresh();
                         account_client_->fetch_devices();
                         account_client_->fetch_sessions();
                         account_client_->fetch_profile();
                     });
    // 会话被撤销 / 资料更新：刷新页面态（资料卡身份、设备节可见性）
    QObject::connect(account_client_, &falcon::desktop::AccountClient::signed_out,
                     this, [this]() {
                         bound_devices_.clear();
                         pending_devices_.clear();
                         sessions_.clear();
                         cloud_avatar_path_.clear();
                         sessions_loading_ = false;
                         sessions_error_.clear();
                         refresh();
                     });
    QObject::connect(account_client_, &falcon::desktop::AccountClient::profile_loaded,
                     this, [this](const falcon::desktop::AccountIdentity& identity) {
                         if (!identity.avatar_url.isEmpty()) {
                             const QString cache_dir = QStandardPaths::writableLocation(
                                 QStandardPaths::CacheLocation);
                             if (QDir().mkpath(cache_dir)) {
                                 cloud_avatar_path_ = QDir(cache_dir).filePath(
                                     QStringLiteral("account-avatar"));
                                 account_client_->fetch_avatar(cloud_avatar_path_);
                             }
                         } else {
                             cloud_avatar_path_.clear();
                         }
                         refresh();
                     });
    QObject::connect(account_client_, &falcon::desktop::AccountClient::avatar_saved,
                     this, [this](const QString& path) {
                         cloud_avatar_path_ = path;
                         refresh();
                     });
    QObject::connect(account_client_, &falcon::desktop::AccountClient::email_changed,
                     this, [this](const falcon::desktop::AccountIdentity&) { refresh(); });
    if (account_client_->is_signed_in()) {
        sessions_loading_ = true;
    }
    refresh();
    if (account_client_->is_signed_in()) {
        account_client_->fetch_devices();
        account_client_->fetch_sessions();
        account_client_->fetch_profile();
    }
}

QWidget* AccountPage::build_sessions_section()
{
    if (account_client_ == nullptr || !account_client_->is_signed_in()) {
        return nullptr;
    }

    auto* card = section_card(tr("登录会话"), this);
    card->setObjectName(QStringLiteral("accountSessionsCard"));
    auto* layout = qobject_cast<QVBoxLayout*>(card->layout());
    auto* caption = new QLabel(
        tr("查看此账号的登录设备；注销其他会话后，该设备需要重新登录。"), card);
    caption->setObjectName("summaryCaption");
    caption->setWordWrap(true);
    layout->addWidget(caption);

    if (!sessions_error_.isEmpty()) {
        auto* error = new QLabel(
            tr("无法读取登录会话：%1").arg(sessions_error_), card);
        error->setObjectName("summaryCaption");
        error->setWordWrap(true);
        layout->addWidget(error);
        if (sessions_.isEmpty()) {
            return card;
        }
    } else if (sessions_loading_) {
        auto* loading = new QLabel(tr("正在加载登录会话…"), card);
        loading->setObjectName("summaryCaption");
        layout->addWidget(loading);
    } else if (sessions_.isEmpty()) {
        auto* empty = new QLabel(tr("暂无其他登录会话"), card);
        empty->setObjectName("summaryCaption");
        layout->addWidget(empty);
        return card;
    }

    for (const falcon::desktop::AccountSession& session : sessions_) {
        const QString device_name = session.device_name.isEmpty()
                                        ? (session.device_id.isEmpty()
                                               ? tr("未知设备")
                                               : session.device_id)
                                        : session.device_name;
        const QString last_seen = session.last_seen_at_ms > 0
                                      ? QDateTime::fromMSecsSinceEpoch(
                                            session.last_seen_at_ms)
                                            .toLocalTime()
                                            .toString(QStringLiteral("yyyy-MM-dd HH:mm"))
                                      : tr("时间未知");
        const QString description = session.current
                                        ? tr("当前设备 · 最近活动 %1").arg(last_seen)
                                        : tr("最近活动 %1").arg(last_seen);
        QWidget* action = nullptr;
        if (!session.current) {
            auto* revoke = new QPushButton(tr("注销此会话"), card);
            revoke->setObjectName("revokeSessionButton");
            revoke->setProperty(kIdProperty, session.id);
            revoke->setProperty("dangerRole", true);
            revoke->setEnabled(!sessions_loading_);
            connect(revoke, &QPushButton::clicked, this,
                    &AccountPage::on_revoke_session);
            action = revoke;
        }
        layout->addWidget(setting_row(device_name, description, action, card));
    }
    return card;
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
    set_header(tr("好友"), {});
    clear_content();
    build_content();
}

void FriendsPage::build_content()
{
    LocalStore& store = LocalStore::instance();
    auto* content = content_layout();
    if (!header_button_created_) {
        auto* add = add_header_small_button(tr("添加好友"), icons::Id::Plus);
        connect(add, &QPushButton::clicked, this, &FriendsPage::on_add_friend);
        header_button_created_ = true;
    }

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
        auto* chat = new QPushButton(tr("发消息"), actions);
        chat->setObjectName("smButton");
        actions_layout->addWidget(chat);
        connect(chat, &QPushButton::clicked, this, [this, id = friend_item.id] { emit chat_requested(id); });
        transfer->setProperty(kIdProperty, friend_item.id);
        transfer->setProperty("friendName", friend_item.name);
        transfer->setEnabled(true);  // local friend presence unknown is not force-disabled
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
                               actions, friends_card, false, QString(),
                               [this, id = friend_item.id] { emit profile_requested(id); });
        if (i < friends.size() - 1) {
            row->setObjectName("friendRow");
            row->setAttribute(Qt::WA_StyledBackground, true);
        }
        friends_layout->addWidget(row);
    }
    content->addWidget(friends_card);

    if (QWidget* cloud = build_cloud_section()) {
        content->addWidget(cloud);
    }
}

QWidget* FriendsPage::build_cloud_section()
{
    if (!cloud_active()) {
        return nullptr;
    }

    auto* card = section_card(tr("云端好友（账号服务端）"), this);
    auto* layout = qobject_cast<QVBoxLayout*>(card->layout());

    auto* caption = new QLabel(
        tr("好友关系以账号服务端为事实源：接受/忽略会同步对方端，"
           "删除在两端同步生效。"), card);
    caption->setObjectName("summaryCaption");
    caption->setWordWrap(true);
    layout->addWidget(caption);

    // 收到的请求：忽略 / 接受（UI-SOC-001 多端同步接受与忽略）
    if (!incoming_requests_.isEmpty()) {
        auto* head = new QLabel(tr("收到的请求"), card);
        head->setObjectName("rowLabel");
        layout->addWidget(head);
        for (int i = 0; i < incoming_requests_.size(); ++i) {
            const falcon::desktop::CloudFriendRequest& req = incoming_requests_.at(i);
            auto* actions = new QWidget(card);
            auto* actions_layout = new QHBoxLayout(actions);
            actions_layout->setContentsMargins(0, 0, 0, 0);
            actions_layout->setSpacing(8);
            auto* ignore = new QPushButton(tr("忽略"), actions);
            ignore->setObjectName("smButton");
            ignore->setProperty(kIdProperty, req.id);
            connect(ignore, &QPushButton::clicked, this, &FriendsPage::on_cloud_ignore_request);
            actions_layout->addWidget(ignore);
            auto* accept = new QPushButton(tr("接受"), actions);
            accept->setObjectName("primaryButton");
            accept->setProperty("btnSm", true);
            accept->setProperty(kIdProperty, req.id);
            connect(accept, &QPushButton::clicked, this, &FriendsPage::on_cloud_accept_request);
            actions_layout->addWidget(accept);
            const QString name =
                req.nickname.isEmpty() ? req.falcon_id : req.nickname;
            auto* row = person_row(avatar_letter(name), name,
                                   tr("来自 %1").arg(req.falcon_id), actions, card);
            if (i < incoming_requests_.size() - 1) {
                row->setObjectName("friendRow");
                row->setAttribute(Qt::WA_StyledBackground, true);
            }
            layout->addWidget(row);
        }
    }

    // 我发出的请求：可撤回（服务端 DELETE /friends/requests/{id}）
    if (!outgoing_requests_.isEmpty()) {
        auto* head = new QLabel(tr("我发出的请求"), card);
        head->setObjectName("rowLabel");
        layout->addWidget(head);
        for (int i = 0; i < outgoing_requests_.size(); ++i) {
            const falcon::desktop::CloudFriendRequest& req = outgoing_requests_.at(i);
            auto* actions = new QWidget(card);
            auto* actions_layout = new QHBoxLayout(actions);
            actions_layout->setContentsMargins(0, 0, 0, 0);
            actions_layout->setSpacing(8);
            auto* withdraw = new QPushButton(tr("撤回"), actions);
            withdraw->setObjectName("smButton");
            withdraw->setProperty("dangerRole", true);
            withdraw->setProperty(kIdProperty, req.id);
            connect(withdraw, &QPushButton::clicked, this, &FriendsPage::on_cloud_withdraw_request);
            actions_layout->addWidget(withdraw);
            const QString name =
                req.nickname.isEmpty() ? req.falcon_id : req.nickname;
            auto* row = person_row(avatar_letter(name), name,
                                   tr("发送给 %1").arg(req.falcon_id), actions, card);
            if (i < outgoing_requests_.size() - 1) {
                row->setObjectName("friendRow");
                row->setAttribute(Qt::WA_StyledBackground, true);
            }
            layout->addWidget(row);
        }
    }

    // 云端好友：删除（服务端 DELETE /friends/{falcon_id}，双方 version +1）
    auto* head2 = new QLabel(tr("云端好友"), card);
    head2->setObjectName("rowLabel");
    layout->addWidget(head2);
    if (cloud_friends_.isEmpty()) {
        auto* empty = new QLabel(tr("暂无云端好友。"), card);
        empty->setObjectName("summaryCaption");
        layout->addWidget(empty);
    }
    for (int i = 0; i < cloud_friends_.size(); ++i) {
        const falcon::desktop::FriendUser& item = cloud_friends_.at(i);
        auto* actions = new QWidget(card);
        auto* actions_layout = new QHBoxLayout(actions);
        actions_layout->setContentsMargins(0, 0, 0, 0);
        actions_layout->setSpacing(8);
        auto* presence = new QLabel(item.online ? tr("在线") : tr("离线"), actions);
        presence->setObjectName("nodeTag");
        presence->setProperty("tagRole", item.online ? QStringLiteral("ok")
                                                       : QStringLiteral("gray"));
        actions_layout->addWidget(presence);
        // 直传入口（UI-SOC-002）：文件实际传输属设备数据通道，本类只做入口
        auto* transfer = new QPushButton(tr("传送文件"), actions);
        transfer->setObjectName("smButton");
        auto* chat = new QPushButton(tr("发消息"), actions);
        chat->setObjectName("smButton");
        actions_layout->addWidget(chat);
        connect(chat, &QPushButton::clicked, this, [this, id = item.falcon_id] { emit chat_requested(id); });
        transfer->setProperty(kIdProperty, item.falcon_id);
        transfer->setProperty("friendName", item.nickname.isEmpty() ? item.falcon_id : item.nickname);
        // UIP-049: explicitly offline cloud friends cannot transfer; button order kept as Message then Send file
        transfer->setEnabled(item.online);
        if (!item.online) transfer->setToolTip(tr("好友离线，暂不可传送文件"));
        connect(transfer, &QPushButton::clicked, this, &FriendsPage::on_transfer);
        actions_layout->addWidget(transfer);
        auto* remove = new QPushButton(tr("删除"), actions);
        remove->setObjectName("smButton");
        remove->setProperty("dangerRole", true);
        remove->setProperty(kIdProperty, item.falcon_id);
        connect(remove, &QPushButton::clicked, this, &FriendsPage::on_cloud_remove_friend);
        actions_layout->addWidget(remove);
        const QString name =
            item.nickname.isEmpty() ? item.falcon_id : item.nickname;
        auto* row = person_row(avatar_letter(name), name, item.falcon_id, actions, card);
        if (i < cloud_friends_.size() - 1) {
            row->setObjectName("friendRow");
            row->setAttribute(Qt::WA_StyledBackground, true);
        }
        layout->addWidget(row);
    }
    return card;
}

void FriendsPage::on_add_friend()
{
    if (!cloud_active()) {
        emit pair_code_requested();
        return;
    }
    bool accepted = false;
    const QString falcon_id = QInputDialog::getText(
        this, tr("添加账号好友"), tr("输入对方的 Falcon ID："),
        QLineEdit::Normal, QString(), &accepted).trimmed();
    if (accepted && !falcon_id.isEmpty()) {
        account_client_->send_friend_request(falcon_id);
    }
}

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
    // UIP-049: no longer write fake demo share records; emit signal for MainWindow to open Airdrop and preselect receiver
    const QString friend_id = button->property(kIdProperty).toString();
    QString friend_name = button->property("friendName").toString();
    if (friend_name.isEmpty()) {
        for (const Friend& f : LocalStore::instance().friends()) {
            if (f.id == friend_id) { friend_name = f.name; break; }
        }
    }
    if (friend_name.isEmpty()) friend_name = friend_id;
    emit transfer_to_friend_requested(friend_id, friend_name);
}

bool FriendsPage::cloud_active() const
{
    return account_client_ != nullptr && account_client_->is_signed_in();
}

void FriendsPage::set_account_client(falcon::desktop::AccountClient* client)
{
    if (account_client_ == client || client == nullptr) {
        return;
    }
    account_client_ = client;
    cloud_sync_timer_ = new QTimer(this);
    cloud_sync_timer_->setInterval(30000);
    connect(cloud_sync_timer_, &QTimer::timeout, this, [this]() {
        if (isVisible()) {
            refresh_cloud_data();
        }
    });
    QObject::connect(account_client_, &falcon::desktop::AccountClient::friend_requests_loaded,
                     this, [this](const QList<falcon::desktop::CloudFriendRequest>& incoming,
                                  const QList<falcon::desktop::CloudFriendRequest>& outgoing) {
                         incoming_requests_ = incoming;
                         outgoing_requests_ = outgoing;
                         refresh();
                     });
    QObject::connect(account_client_, &falcon::desktop::AccountClient::friends_loaded,
                     this, [this](qint64 version, const QList<falcon::desktop::FriendUser>& friends) {
                         friends_version_ = version;
                         cloud_friends_ = friends;
                         refresh();
                     });
    // 会话被撤销：回到本地口径
    QObject::connect(account_client_, &falcon::desktop::AccountClient::signed_out,
                     this, [this]() {
                         cloud_sync_timer_->stop();
                         refresh();
                     });
    // 登录成功：拉取关系面（好友请求 + 好友列表）。set_account_client 通常
    // 先于登录发生，故在 signed_in 时再拉一次。
    QObject::connect(account_client_, &falcon::desktop::AccountClient::signed_in,
                     this, [this](const falcon::desktop::AccountIdentity&) {
                         refresh_cloud_data();
                         cloud_sync_timer_->start();
                     });
    refresh();
    if (account_client_->is_signed_in()) {
        refresh_cloud_data();
        cloud_sync_timer_->start();
    }
}

void FriendsPage::refresh_cloud_data()
{
    if (!cloud_active()) {
        return;
    }
    account_client_->fetch_friend_requests();
    account_client_->fetch_friends();
}

void FriendsPage::on_cloud_accept_request()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button || account_client_ == nullptr) {
        return;
    }
    account_client_->accept_friend_request(button->property(kIdProperty).toString());
}

void FriendsPage::on_cloud_ignore_request()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button || account_client_ == nullptr) {
        return;
    }
    account_client_->ignore_friend_request(button->property(kIdProperty).toString());
}

void FriendsPage::on_cloud_withdraw_request()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button || account_client_ == nullptr) {
        return;
    }
    account_client_->withdraw_friend_request(button->property(kIdProperty).toString());
}

void FriendsPage::on_cloud_remove_friend()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button || account_client_ == nullptr) {
        return;
    }
    account_client_->remove_friend(button->property(kIdProperty).toString());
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
    set_header(tr("分享组"), {});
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
        grid->addWidget(group_card(groups.at(i), this, SLOT(on_remove_group()), groups_card,
                                    [this](const QString& id) { emit profile_requested(id); }),
                        i / 2, i % 2);
    }
    groups_layout->addLayout(grid);
    content->addWidget(groups_card);

    if (QWidget* cloud = build_cloud_section()) {
        content->addWidget(cloud);
    }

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
        auto* devices_grid = new QGridLayout();
        devices_grid->setSpacing(12);
        for (int i = 0; i < cards.size(); ++i) {
            devices_grid->addWidget(cards.at(i), i / 3, i % 3);
        }
        devices_layout->addLayout(devices_grid);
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

bool ShareGroupsPage::cloud_active() const
{
    return account_client_ != nullptr && account_client_->is_signed_in();
}

void ShareGroupsPage::set_account_client(falcon::desktop::AccountClient* client)
{
    if (account_client_ == client || client == nullptr) {
        return;
    }
    account_client_ = client;
    secret_store_ = new falcon::desktop::SecureSecretStore(this);
    group_key_service_ = new falcon::desktop::GroupKeyService(
        account_client_, secret_store_, this);
    connect(group_key_service_, &falcon::desktop::GroupKeyService::device_binding_pending,
            this, [this](const QString&, const QString&) {
                device_binding_pending_ = true;
                refresh();
            });
    connect(group_key_service_, &falcon::desktop::GroupKeyService::device_bound,
            this, [this](const QString&) {
                device_binding_pending_ = false;
                refresh();
            });
    connect(group_key_service_, &falcon::desktop::GroupKeyService::device_unbound,
            this, [this]() {
                device_binding_pending_ = false;
                refresh();
            });
    connect(group_key_service_,
            &falcon::desktop::GroupKeyService::group_key_rotation_completed,
            this, [this](const QString&, qint64 version, qint64 distributed) {
                rotation_in_progress_ = false;
                rotation_key_version_ = version;
                rotation_distributed_ = distributed;
                refresh();
            });
    connect(group_key_service_, &falcon::desktop::GroupKeyService::group_key_available,
            this, [this](const QString&, qint64) {
                QMessageBox::information(this, tr("分享组密钥"),
                                         tr("当前设备的组密钥已安全保存。"));
                refresh();
            });
    connect(group_key_service_, &falcon::desktop::GroupKeyService::operation_failed,
            this, [this](const QString& operation, const QString& reason) {
                const bool rotation_error =
                    operation == QLatin1String("rotate") ||
                    operation == QLatin1String("distribute");
                if (rotation_error) {
                    rotation_in_progress_ = false;
                }
                const QString detail = operation == QLatin1String("distribute")
                    ? reason + tr("\n可以再次点击“轮换密钥”重试分发。")
                    : reason;
                QMessageBox::warning(this, tr("分享组密钥"), detail);
                if (rotation_error) {
                    QTimer::singleShot(0, this, &ShareGroupsPage::refresh);
                }
            });
    cloud_sync_timer_ = new QTimer(this);
    cloud_sync_timer_->setInterval(30000);
    connect(cloud_sync_timer_, &QTimer::timeout, this, [this]() {
        if (isVisible() && cloud_active()) {
            account_client_->fetch_groups();
        }
    });
    QObject::connect(account_client_, &falcon::desktop::AccountClient::groups_loaded,
                     this, [this](const QList<falcon::desktop::CloudShareGroup>& groups) {
                         cloud_groups_ = groups;
                         refresh();
                     });
    QObject::connect(account_client_, &falcon::desktop::AccountClient::group_created,
                     this, [this](const falcon::desktop::CloudShareGroup&) { refresh(); });
    QObject::connect(account_client_, &falcon::desktop::AccountClient::group_member_invited,
                     this, [this](const QString&, const QString&) { refresh(); });
    QObject::connect(account_client_, &falcon::desktop::AccountClient::group_permissions_updated,
                     this, [this](qint64) { refresh(); });
    QObject::connect(account_client_, &falcon::desktop::AccountClient::current_group_key_loaded,
                     this, [this](qint64, const QString&, const QString&) { refresh(); });
    // 会话被撤销：回到本地口径
    QObject::connect(account_client_, &falcon::desktop::AccountClient::signed_out,
                     this, [this]() {
                         cloud_sync_timer_->stop();
                         device_binding_pending_ = false;
                         refresh();
                     });
    // 登录成功：拉取分享组列表（同好友页，set_account_client 可能先于登录）
    QObject::connect(account_client_, &falcon::desktop::AccountClient::signed_in,
                     this, [this](const falcon::desktop::AccountIdentity&) {
                         account_client_->fetch_groups();
                         cloud_sync_timer_->start();
                     });
    refresh();
    if (account_client_->is_signed_in()) {
        account_client_->fetch_groups();
        cloud_sync_timer_->start();
    }
}

QWidget* ShareGroupsPage::build_cloud_section()
{
    if (!cloud_active()) {
        return nullptr;
    }

    auto* card = section_card(tr("云端分享组（账号服务端）"), this);
    auto* layout = qobject_cast<QVBoxLayout*>(card->layout());

    auto* caption = new QLabel(
        tr("以账号服务端为事实源：邀请成员、三类权限（文件/下载记录/词库）、"
           "密钥轮换与删除组均作用于服务端，成员端可见。"), card);
    caption->setObjectName("summaryCaption");
    caption->setWordWrap(true);
    layout->addWidget(caption);

    auto* bind_device = new QPushButton(
        group_key_service_ && !group_key_service_->device_id().isEmpty()
            ? tr("此桌面已绑定")
            : (device_binding_pending_ ? tr("等待账号页确认绑定")
                                      : tr("绑定此桌面设备")),
        card);
    bind_device->setObjectName("bindGroupKeyDeviceButton");
    bind_device->setEnabled(group_key_service_ && account_client_ &&
        account_client_->is_signed_in() &&
        group_key_service_->device_id().isEmpty() && !device_binding_pending_);
    connect(bind_device, &QPushButton::clicked,
            this, &ShareGroupsPage::on_bind_this_device);
    layout->addWidget(bind_device);

    // 只有安全存储成功且服务器收齐所有设备包装后，才显示轮换完成。
    if (rotation_distributed_ > 0) {
        auto* notice = new QLabel(
            tr("密钥版本 %1 已分发给 %2 台设备。")
                .arg(rotation_key_version_).arg(rotation_distributed_), card);
        notice->setObjectName("summaryCaption");
        notice->setWordWrap(true);
        layout->addWidget(notice);
    }

    if (cloud_groups_.isEmpty()) {
        auto* empty = new QLabel(tr("暂无云端分享组。"), card);
        empty->setObjectName("summaryCaption");
        layout->addWidget(empty);
        return card;
    }

    for (const falcon::desktop::CloudShareGroup& group : cloud_groups_) {
        // 组行：名字 + 角色/版本 + 操作钮
        const bool is_owner = group.role == QLatin1String("owner");
        const bool invited = group.state == QLatin1String("invited");
        const bool is_active = group.state == QLatin1String("active");
        const QString role = invited ? tr("待接受邀请")
                                     : (is_owner ? tr("所有者") : tr("成员"));
        const QString meta = tr("%1 · 权限 v%2 · 密钥 v%3")
                                 .arg(role)
                                 .arg(group.permission_version)
                                 .arg(group.key_version);
        auto* actions = new QWidget(card);
        auto* actions_layout = new QHBoxLayout(actions);
        actions_layout->setContentsMargins(0, 0, 0, 0);
        actions_layout->setSpacing(8);
        if (invited) {
            auto* accept = new QPushButton(tr("接受邀请"), actions);
            accept->setObjectName("acceptGroupInvitationButton");
            accept->setProperty(kIdProperty, group.id);
            connect(accept, &QPushButton::clicked,
                    this, &ShareGroupsPage::on_cloud_accept_invitation);
            actions_layout->addWidget(accept);
        }
        // owner：内联 Falcon ID 输入 + 邀请（同行取文本，避免模态弹层）
        auto* invite_edit = new QLineEdit(actions);
        invite_edit->setObjectName(QStringLiteral("inviteEdit"));
        invite_edit->setPlaceholderText(tr("成员 Falcon ID"));
        invite_edit->setFixedWidth(160);
        invite_edit->setEnabled(is_owner);   // 邀请是 owner 动作（服务端 group_forbidden）
        actions_layout->addWidget(invite_edit);
        auto* invite = new QPushButton(tr("邀请成员"), actions);
        invite->setObjectName("smButton");
        invite->setProperty(kIdProperty, group.id);
        invite->setEnabled(is_owner);
        connect(invite, &QPushButton::clicked, this, &ShareGroupsPage::on_cloud_invite_member);
        actions_layout->addWidget(invite);
        auto* rotate = new QPushButton(tr("轮换密钥"), actions);
        rotate->setObjectName("smButton");
        rotate->setProperty(kIdProperty, group.id);
        const bool has_key_recipient = std::any_of(
            group.members.cbegin(), group.members.cend(),
            [](const falcon::desktop::CloudGroupMember& member) {
                return member.state == QLatin1String("active")
                       && !member.devices.isEmpty();
            });
        rotate->setEnabled(is_owner && has_key_recipient &&
                           !rotation_in_progress_);
        if (is_owner && !has_key_recipient) {
            rotate->setToolTip(tr("至少需要一台已加入成员的已绑定设备。"));
        } else if (is_owner && rotation_in_progress_) {
            rotate->setToolTip(tr("密钥轮换正在处理。"));
        }
        connect(rotate, &QPushButton::clicked, this, &ShareGroupsPage::on_cloud_rotate_key);
        actions_layout->addWidget(rotate);
        auto* fetch_key = new QPushButton(tr("同步密钥"), actions);
        fetch_key->setObjectName("smButton");
        fetch_key->setProperty(kIdProperty, group.id);
        const bool can_fetch_key = group.key_version > 0 &&
            group_key_service_ && !group_key_service_->device_id().isEmpty();
        fetch_key->setEnabled(is_active && can_fetch_key);
        if (is_active && group.key_version > 0 && !can_fetch_key) {
            fetch_key->setToolTip(tr("请先在账号页确认本机设备绑定。"));
        }
        connect(fetch_key, &QPushButton::clicked,
                this, &ShareGroupsPage::on_cloud_fetch_group_key);
        actions_layout->addWidget(fetch_key);
        auto* remove = new QPushButton(tr("删除组"), actions);
        remove->setObjectName("smButton");
        remove->setProperty("dangerRole", true);
        remove->setProperty(kIdProperty, group.id);
        remove->setEnabled(is_owner);
        connect(remove, &QPushButton::clicked, this, &ShareGroupsPage::on_cloud_remove_group);
        actions_layout->addWidget(remove);

        layout->addWidget(setting_row(group.name, meta, actions, card));

        if (!invited) {
            for (const falcon::desktop::CloudGroupMember& member : group.members) {
                const bool self = member.falcon_id == account_client_->identity().falcon_id;
                auto* member_actions = new QWidget(card);
                auto* member_actions_layout = new QHBoxLayout(member_actions);
                member_actions_layout->setContentsMargins(0, 0, 0, 0);
                if (is_owner && !self) {
                    auto* remove_member = new QPushButton(tr("移除成员"), member_actions);
                    remove_member->setObjectName("removeGroupMemberButton");
                    remove_member->setProperty(kIdProperty, group.id);
                    remove_member->setProperty("falcon_id", member.falcon_id);
                    connect(remove_member, &QPushButton::clicked,
                            this, &ShareGroupsPage::on_cloud_remove_member);
                    member_actions_layout->addWidget(remove_member);
                }
                const QString display_name = member.nickname.isEmpty()
                                                 ? member.falcon_id
                                                 : member.nickname;
                const QString state = member.state == QLatin1String("invited")
                                          ? tr("待接受")
                                          : tr("已加入");
                const QString devices = member.devices.isEmpty()
                                            ? tr("尚无已绑定设备")
                                            : tr("设备：%1").arg(member.devices.join(tr("、")));
                auto* member_row = person_row(avatar_letter(display_name), display_name,
                                              tr("%1 · %2 · %3")
                                                  .arg(member.falcon_id, state, devices),
                                              member_actions, card);
                member_row->setObjectName("cloudGroupMemberRow");
                layout->addWidget(member_row);
            }
        }

        // 「权限正在更新」判据：key_version_seen 落后（服务端明文）
        if (group.key_version_seen < group.key_version) {
            auto* pending = new QLabel(tr("权限正在更新（密钥版本落后）"), card);
            pending->setObjectName("summaryCaption");
            layout->addWidget(pending);
        }

        // owner 权限编辑行：三类权限勾选 + 保存（服务端无当前权限读取面，
        // 勾选后保存即整体覆盖）
        if (is_owner) {
            auto* perm_row = new QWidget(card);
            auto* perm_layout = new QHBoxLayout(perm_row);
            perm_layout->setContentsMargins(0, 0, 0, 0);
            perm_layout->setSpacing(10);
            for (const auto& spec : {
                     std::pair<QString, const char*>(tr("文件"), "permFiles"),
                     std::pair<QString, const char*>(tr("下载记录"), "permDownloads"),
                     std::pair<QString, const char*>(tr("词库"), "permDictionary"),
                 }) {
                auto* check = new QCheckBox(spec.first, perm_row);
                check->setObjectName(spec.second);
                if (group.has_permissions) {
                    if (qstrcmp(spec.second, "permFiles") == 0) {
                        check->setChecked(group.files_allowed);
                    } else if (qstrcmp(spec.second, "permDownloads") == 0) {
                        check->setChecked(group.downloads_allowed);
                    } else {
                        check->setChecked(group.dictionary_allowed);
                    }
                }
                perm_layout->addWidget(check);
            }
            perm_layout->addStretch(1);
            auto* save = new QPushButton(tr("保存权限"), perm_row);
            save->setObjectName("smButton");
            save->setProperty(kIdProperty, group.id);
            connect(save, &QPushButton::clicked, this, &ShareGroupsPage::on_cloud_save_permissions);
            perm_layout->addWidget(save);
            layout->addWidget(perm_row);
        }
    }
    return card;
}

void ShareGroupsPage::on_cloud_invite_member()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button || account_client_ == nullptr) {
        return;
    }
    // 同行内联 Falcon ID 输入（#inviteEdit）
    auto* edit = button->parentWidget() != nullptr
                     ? button->parentWidget()->findChild<QLineEdit*>(
                           QStringLiteral("inviteEdit"))
                     : nullptr;
    if (edit == nullptr) {
        return;
    }
    const QString falcon_id = edit->text().trimmed();
    if (falcon_id.isEmpty()) {
        return;
    }
    edit->clear();
    account_client_->invite_group_member(button->property(kIdProperty).toString(), falcon_id);
}

void ShareGroupsPage::on_cloud_save_permissions()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button || account_client_ == nullptr) {
        return;
    }
    // 同行右侧权限行的三个勾选框（文件 / 下载记录 / 词库）
    auto* perm_row = button->parentWidget();
    if (perm_row == nullptr) {
        return;
    }
    auto* files = perm_row->findChild<QCheckBox*>(QStringLiteral("permFiles"));
    auto* downloads = perm_row->findChild<QCheckBox*>(QStringLiteral("permDownloads"));
    auto* dictionary = perm_row->findChild<QCheckBox*>(QStringLiteral("permDictionary"));
    if (files == nullptr || downloads == nullptr || dictionary == nullptr) {
        return;
    }
    account_client_->set_group_permissions(button->property(kIdProperty).toString(),
                                           files->isChecked(), downloads->isChecked(),
                                           dictionary->isChecked());
}

void ShareGroupsPage::on_cloud_rotate_key()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button || account_client_ == nullptr) {
        return;
    }
    if (group_key_service_) {
        const QString group_id = button->property(kIdProperty).toString();
        rotation_in_progress_ = true;
        button->setEnabled(false);
        group_key_service_->rotate_group_key(group_id);
    }
}

void ShareGroupsPage::on_cloud_fetch_group_key()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button || !group_key_service_) return;
    group_key_service_->fetch_current_group_key(
        button->property(kIdProperty).toString());
}

void ShareGroupsPage::on_bind_this_device()
{
    if (group_key_service_) group_key_service_->ensure_device_binding();
}

void ShareGroupsPage::on_cloud_remove_group()
{
    // 无二次确认弹窗（与本地删除组动作同口径，见 on_remove_group）
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button || account_client_ == nullptr) {
        return;
    }
    account_client_->delete_group(button->property(kIdProperty).toString());
}

void ShareGroupsPage::on_cloud_accept_invitation()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (button != nullptr && account_client_ != nullptr) {
        account_client_->accept_group_invitation(
            button->property(kIdProperty).toString());
    }
}

void ShareGroupsPage::on_cloud_remove_member()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (button != nullptr && account_client_ != nullptr) {
        account_client_->remove_group_member(
            button->property(kIdProperty).toString(),
            button->property("falcon_id").toString());
    }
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
    set_header(tr("分享记录"), {});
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
    head->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto* head_layout = new QHBoxLayout(head);
    head_layout->setContentsMargins(0, 0, 0, 0);
    head_layout->setSpacing(10);
    auto* head_text = new QVBoxLayout();
    head_text->setSpacing(2);
    auto* title_label = new QLabel(tr("全部记录"), head);
    // 差异 33:原型该节头同样是 .section-card h3(14px/700 正文色)
    title_label->setObjectName("sectionTitle");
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
    QVector<DataTableRow> rows;
    for (const ShareRecord& record : records) {
        DataTableBadgeRole status_role = DataTableBadgeRole::Muted;
        if (record.status == QLatin1String(share_status::kSending)) {
            status_role = DataTableBadgeRole::Info;
        } else if (record.status == QLatin1String(share_status::kCompleted)) {
            status_role = DataTableBadgeRole::Success;
        } else if (record.status == QLatin1String(share_status::kFailed)) {
            status_role = DataTableBadgeRole::Danger;
        }
        rows.append({
            DataTableCell::title_with_detail(record.content, record.size),
            DataTableCell::text(record.target),
            DataTableCell::badge(record.method, DataTableBadgeRole::Accent),
            DataTableCell::text(format_timestamp(record.created_at)),
            DataTableCell::badge(share_status_label(record.status), status_role),
        });
    }
    if (rows.isEmpty()) {
        rows.append({DataTableCell::text(filter_index_ == 2
                                             ? tr("暂无分组分享记录")
                                             : tr("暂无分享记录")),
                     DataTableCell::text(QStringLiteral("—")),
                     DataTableCell::text(QStringLiteral("—")),
                     DataTableCell::text(QStringLiteral("—")),
                     DataTableCell::text(QStringLiteral("—"))});
    }
    auto* records_table = data_table(
        QStringList() << tr("内容") << tr("对象") << tr("方式") << tr("时间") << tr("状态"),
        rows, records_card);
    records_layout->addWidget(records_table, 1);
    auto* clear = new QPushButton(tr("清空记录"), records_card);
    clear->setObjectName("toolButton");
    connect(clear, &QPushButton::clicked, this, &ShareRecordsPage::on_clear_records);
    records_layout->addWidget(clear, 0, Qt::AlignRight);
    records_card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    content->addWidget(records_card, 1);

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
