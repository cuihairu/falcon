/**
 * @file social_pages.hpp
 * @brief ui-next 社交域页面：账号 / 好友 / 分享组 / 分享记录（真实 LocalStore 数据）
 *
 * @author Falcon Team
 * @date 2026-11-27
 */

#pragma once

#include "widgets/proto_page.hpp"
#include "services/account_client.hpp"
#include "services/group_key_service.hpp"
#include "services/secure_secret_store.hpp"

#include <QList>

class QTimer;

namespace falcon::desktop::proto {

/** 账号：资料卡 + 统计 + 账号安全 + 演进路径 + 关系能力入口 */
class AccountPage : public ProtoPage
{
    Q_OBJECT
public:
    explicit AccountPage(QWidget* parent = nullptr);

    void refresh();

    /// 注入账号服务端客户端（ACC-SRV-004）：非空且已登录时账号页渲染云端
    /// 可信设备（待确认可确认、已绑定可解绑）；为空时维持本地原型口径。
    void set_account_client(falcon::desktop::AccountClient* client);

signals:
    void home_requested();
    void edit_profile_requested();
    void friends_requested();
    /// Requests jumping to device page when Login Device Management -> View is clicked while signed out / no session card (UIP-048)
    void device_management_requested();
    void share_groups_requested();
    void share_records_requested();
    void login_requested();
    void change_email_requested();

private slots:
    void on_edit_profile();
    void on_friends();
    void on_share_groups();
    void on_share_records();
    void on_login();
    void on_logout();
    void on_revoke_session();
    void on_confirm_device();
    void on_revoke_device();

private:
    void build_content();
    QWidget* build_device_section();   ///< 账号页设备节（account_client 在场时）
    QWidget* build_sessions_section(); ///< 账号页登录会话节（当前会话不可被远端注销）
    void sync_device_lists(const QList<falcon::desktop::BoundDevice>& bound,
                           const QList<falcon::desktop::PendingDevice>& pending);

    falcon::desktop::AccountClient* account_client_ = nullptr;
    // 最近一次设备列表快照（refresh 重建控件后仍能展示，避免异步到达即丢失）
    QList<falcon::desktop::BoundDevice> bound_devices_;
    QList<falcon::desktop::PendingDevice> pending_devices_;
    QList<falcon::desktop::AccountSession> sessions_;
    bool sessions_loading_ = false;
    QString sessions_error_;
    QString cloud_avatar_path_;
};

/** 好友：请求处理 + 好友列表 + 添加好友 */
class FriendsPage : public ProtoPage
{
    Q_OBJECT
public:
    explicit FriendsPage(QWidget* parent = nullptr);

    void refresh();

    /// 注入账号服务端客户端（ACC-SRV-005 / UI-SOC-001）：非空且已登录时
    /// 渲染云端好友请求与好友列表（接受/忽略/撤回/删除走服务端）；为空时
    /// 维持本地原型口径。
    void set_account_client(falcon::desktop::AccountClient* client);

signals:
    void pair_code_requested();
    void chat_requested(const QString& id);
    /// Friend row Send file: request jumping to Airdrop with preselected receiver (id/name, no fake record written; UIP-049)
    void transfer_to_friend_requested(const QString& id, const QString& name);
    /// Friend name / group member chip click: open the other's profile (UIP-054)
    void profile_requested(const QString& id);

private slots:
    void on_add_friend();
    void on_accept_request();
    void on_reject_request();
    void on_remove_friend();
    void on_transfer();
    // 云端动作（account_client_ 在场时）
    void on_cloud_accept_request();
    void on_cloud_ignore_request();
    void on_cloud_withdraw_request();
    void on_cloud_remove_friend();
    void refresh_cloud_data();

private:
    void build_content();
    QWidget* build_cloud_section();   ///< 云端好友节（account_client 在场时）
    /// 页头徽标语义：云端好友节在场即「云端」，否则维持本地口径「本机」
    bool cloud_active() const;

    bool header_button_created_ = false;
    falcon::desktop::AccountClient* account_client_ = nullptr;
    QTimer* cloud_sync_timer_ = nullptr;
    // 最近一次云端快照（refresh 重建控件后仍能展示，避免异步到达即丢失）
    QList<falcon::desktop::CloudFriendRequest> incoming_requests_;
    QList<falcon::desktop::CloudFriendRequest> outgoing_requests_;
    qint64 friends_version_ = 0;
    QList<falcon::desktop::FriendUser> cloud_friends_;
};

/** 分享组：组列表 + 新建 + 组内设备 */
class ShareGroupsPage : public ProtoPage
{
    Q_OBJECT
public:
    explicit ShareGroupsPage(QWidget* parent = nullptr);

    void refresh();

    /// 注入账号服务端客户端（ACC-SRV-005 / UI-SOC-003~006 的服务面）：
    /// 非空且已登录时渲染云端分享组（邀请成员、三类权限、密钥轮换、
    /// 删除组）；为空时维持本地原型口径。
    void set_account_client(falcon::desktop::AccountClient* client);

signals:
    /// Group member chip click: open the other's profile (UIP-054)
    void profile_requested(const QString& id);

private slots:
    void on_create_group();
    void on_remove_group();
    // 云端动作（account_client_ 在场时）
    void on_cloud_invite_member();
    void on_cloud_save_permissions();
    void on_cloud_rotate_key();
    void on_cloud_remove_group();
    void on_cloud_accept_invitation();
    void on_cloud_remove_member();
    void on_cloud_fetch_group_key();
    void on_bind_this_device();

private:
    void build_content();
    QWidget* build_cloud_section();   ///< 云端分享组节（account_client 在场时）
    bool cloud_active() const;

    bool header_button_created_ = false;
    falcon::desktop::AccountClient* account_client_ = nullptr;
    falcon::desktop::SecureSecretStore* secret_store_ = nullptr;
public:
    /// The page-owned device identity/key service (NAS-014 reads the device
    /// signing seed from it when opening a NAS task panel).
    falcon::desktop::GroupKeyService* group_key_service() const {
        return group_key_service_;
    }

private:
    falcon::desktop::GroupKeyService* group_key_service_ = nullptr;
    QTimer* cloud_sync_timer_ = nullptr;
    // 最近一次云端快照（refresh 重建控件后仍能展示）
    QList<falcon::desktop::CloudShareGroup> cloud_groups_;
    // 最近一次本地安全保存且服务端完整激活的密钥轮换
    qint64 rotation_key_version_ = 0;
    qint64 rotation_distributed_ = 0;
    bool rotation_in_progress_ = false;
    bool device_binding_pending_ = false;
};

/** 分享记录：全部记录表 + 清空 */
class ShareRecordsPage : public ProtoPage
{
    Q_OBJECT
public:
    explicit ShareRecordsPage(QWidget* parent = nullptr);

    void refresh();

private slots:
    void on_clear_records();
    void on_filter_changed(int index);

private:
    void build_content();
    int filter_index_ = 0;
};

} // namespace falcon::desktop::proto
