/**
 * @file account_client.hpp
 * @brief 账号服务客户端：邮箱验证注册/登录、会话、资料、设备绑定、换邮箱
 *
 * 对接 falcon-accountd 的 `/api/v1` REST 面（契约见
 * `docs/design/account-service.md` §5）：
 *
 *   - 邮箱验证注册（UI-ACC-001）：`POST /auth/code` + `/auth/verify-code`
 *   - 会话（UI-ACC-002）：access/refresh 双令牌、`GET /sessions`、
 *     `DELETE /sessions/{id}`（踢除即失效）、`POST /auth/refresh` 旋转、
 *     `POST /auth/logout`
 *   - 资料同步（UI-ACC-003）：`GET/PUT /profile`、`PUT /profile/avatar`、
 *     `GET /profile/avatar`
 *   - 设备绑定/解绑（UI-ACC-004/005）：`GET /devices`、
 *     `POST /devices/{id}/confirm`、`DELETE /devices/{id}`
 *   - 换邮箱（UI-ACC-006）：`POST /auth/email-change/request` + `/confirm`
 *     （falcon_id 不变）
 *   - 好友（UI-SOC-001）：`POST/GET /friends/requests`、`…/{id}/accept|ignore`、
 *     `DELETE /friends/requests/{id}`、`GET /friends`、`DELETE /friends/{falcon_id}`
 *   - 分享组服务面（UI-SOC-003/004/005/006）：`POST/GET /groups`、
 *     `…/{id}/members`（邀请/移除）、`…/invitations/{id}/accept`、
 *     `PUT /groups/{id}/permissions`、`…/keys`（轮换第一步：只回 recipient 清单）、
 *     `…/keys/{version}/wraps`（轮换第二步：回填逐设备密文）、
 *     `GET …/keys/current`、`DELETE /groups/{id}`
 *
 * 边界：好友直传（UI-SOC-002）与组内文件/词库的实际传输不经过本类——
 * 那是设备数据通道的职责；本类只覆盖服务端的**关系/权限/密钥搬运**面。
 * 组密钥明文只在成员设备内存中（服务端只搬密文），本类只搬运
 * recipient 清单与 wrapped_key 字节，不生成 x25519 包装（设备身份层职责）。
 * 服务端未提供「组员列表」读取面（§3.6 契约只有成员变更动作），成员端
 * 只能凭 `permission_version` 变化感知「有变更」，无逐员明细。
 *
 * 令牌保管：access/refresh 双令牌落本地凭据文件（默认
 * QStandardPaths::AppConfigLocation/account_identity.json，测试可改路径）。
 * refresh 是旋转的（服务端明文：单次有效），每次 refresh 后**立即**以新值
 * 覆盖落盘；已旋转 token 被重放会由服务端撤销整条旋转链（失窃检测），
 * 客户端在鉴权面收到 unauthorized 时视同「会话已失窃」——本地凭据清空、
 * 强制重登。
 *
 * 边界：设备侧的 challenge/attest（Ed25519 签名证明）不在本类——那是
 * ACC-SRV-006 的 daemon 授权门职责；本类只覆盖「已登录用户在『我的设备』
 * 确认/解除」的账号侧动作。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <QObject>
#include <utility>

class QNetworkAccessManager;
class QNetworkReply;

namespace falcon::desktop {

/** 已验证的账号身份（`/auth/verify-code` 与 `/profile` 的合并视图） */
struct AccountIdentity {
    QString falcon_id;
    QString email;
    QString nickname;
    QString avatar_url;
    bool email_verified = false;
    /** access token 的到期时刻（毫秒 epoch；0 = 未知） */
    qint64 access_expires_at_ms = 0;
};

/** 一行会话（`GET /sessions`） */
struct AccountSession {
    QString id;
    QString device_id;
    QString device_name;
    bool current = false;
    qint64 created_at_ms = 0;
    qint64 last_seen_at_ms = 0;
};

/** 已绑定设备（`GET /devices.devices`） */
struct BoundDevice {
    QString id;
    QString name;
    QString fingerprint;
    QString x25519_pub;
    QString state;
    qint64 confirmed_at_ms = 0;
};

/** 待确认的绑定请求（`GET /devices.pending`） */
struct PendingDevice {
    QString id;
    QString display_code;
    QString name;
    QString x25519_pub;
    qint64 requested_at_ms = 0;
};

/** 一个好友（`GET /friends.friends`、`GET /friends/requests.*` 的用户简形） */
struct FriendUser {
    QString falcon_id;
    QString nickname;
    bool online = false;
};

/**
 * 一条好友请求（`GET /friends/requests`）。
 * incoming = 别人发给我的（对端在 from_ 里），outgoing = 我发出的（在 to_ 里）。
 */
struct CloudFriendRequest {
    QString id;
    QString falcon_id;
    QString nickname;
    bool incoming = false;
    qint64 created_at_ms = 0;
};

/** 分享组成员一行（仅 owner/active 成员可见） */
struct CloudGroupMember {
    QString falcon_id;
    QString nickname;
    QString role;
    QString state;
    QStringList devices;
};

/** 分享组一行（`GET /groups.groups`）。role = owner | member。
    key_version_seen < key_version 即「权限正在更新」的客户端判据（服务端明文）。
    state = invited | active；roster 在 owner/active 成员视图包含 active/invited
    成员及其已绑定设备。被邀者尚未接受时只得到自己的邀请状态，不见组成员。 */
struct CloudShareGroup {
    QString id;
    QString name;
    QString role;              // owner | member
    QString state;             // invited | active
    qint64 permission_version = 0;
    qint64 key_version = 0;
    qint64 key_version_seen = 0;
    bool has_permissions = false;
    bool files_allowed = false;
    bool downloads_allowed = false;
    bool dictionary_allowed = false;
    QList<CloudGroupMember> members;
};

/** 密钥轮换的第一步应答里列出的包装目标（active 成员的 bound 设备） */
struct KeyWrapRecipient {
    QString device_id;
    QString x25519_pub;
};

/**
 * @brief 账号服务端客户端（异步，全信号回调）
 *
 * 无同步阻塞调用：每个动作发一个网络请求，结果经信号返回。回复解析按
 * 「本次动作」分发（动作随 lambda 闭包携带），不靠 URL 嗅探——同一路径
 * 在 GET 与 PUT/DELETE 间复用（`/profile`、`/devices`）时也不会串。
 */
class AccountClient : public QObject
{
    Q_OBJECT

public:
    explicit AccountClient(QObject* parent = nullptr);
    ~AccountClient() override;

    /** 注入 NetworkAccessManager（测试用；缺省自建） */
    AccountClient(QNetworkAccessManager* nam, QObject* parent = nullptr);

    void set_server_url(const QString& url);
    QString server_url() const;

    /** 本地凭据文件路径（测试可指到临时目录） */
    void set_store_path(const QString& path);
    QString store_path() const;

    /// 启动时调用：读本地凭据，有则恢复身份与令牌。
    /// 返回是否已有可用凭据。
    bool restore_local_session();

    // ---- 邮箱验证注册 / 登录（UI-ACC-001）----

    /** 请求验证码。purpose = "register"（首次）或 "login"（已注册） */
    void request_code(const QString& email, const QString& purpose);

    /** 校验验证码并换取令牌；成功即登录（发 signed_in） */
    void verify_code(const QString& email, const QString& code,
                     const QString& purpose);

    // ---- 会话（UI-ACC-002）----

    void fetch_sessions();
    void revoke_session(const QString& session_id);
    void logout();

    /** 用 refresh token 换新 access（旋转：refresh 亦被替换） */
    void refresh_session();

    // ---- 资料（UI-ACC-003）----

    void fetch_profile();
    void set_nickname(const QString& nickname);
    void upload_avatar(const QString& file_path);
    void fetch_avatar(const QString& out_file_path);

    // ---- 设备绑定 / 解绑（UI-ACC-004 / UI-ACC-005）----

    void fetch_devices();
    void request_device_bind(const QString& name, const QString& display_code,
                             const QString& signing_pub,
                             const QString& x25519_pub);
    void confirm_device(const QString& device_id);
    void revoke_device(const QString& device_id);

    // ---- 换邮箱（UI-ACC-006）----

    void request_email_change(const QString& new_email);
    void confirm_email_change(const QString& old_code, const QString& new_code);

    // ---- 好友（UI-SOC-001）----

    /** 发起好友请求；同 pending 幂等返回原请求 */
    void send_friend_request(const QString& target_falcon_id);
    void fetch_friend_requests();
    void accept_friend_request(const QString& request_id);
    void ignore_friend_request(const QString& request_id);
    void withdraw_friend_request(const QString& request_id);
    void fetch_friends();
    void remove_friend(const QString& falcon_id);

    // ---- 分享组（UI-SOC-003/004/005/006 的服务面）----

    void create_group(const QString& name);
    void fetch_groups();
    void invite_group_member(const QString& group_id, const QString& falcon_id);
    void accept_group_invitation(const QString& group_id);
    void remove_group_member(const QString& group_id, const QString& falcon_id);
    /** 三类权限任一子集：files / downloads / dictionary */
    void set_group_permissions(const QString& group_id, bool files, bool downloads,
                               bool dictionary);
    /** 密钥轮换第一步：服务端只回包装目标清单，新组密钥由本端本地生成 */
    void rotate_group_key(const QString& group_id, const QString& device_id);
    /** 密钥轮换第二步：逐设备包装后的密文回填（明文密钥只在本端内存） */
    void distribute_group_key_wraps(const QString& group_id, qint64 version,
                                   const QString& rotation_device_id,
                                   const QList<std::pair<QString, QString>>& wraps);
    /** 取当前生效的组密钥副本（本用户 bound 设备的密文包装） */
    void fetch_current_group_key(const QString& group_id,
                                 const QString& device_id = {});
    void delete_group(const QString& group_id);

    AccountIdentity identity() const;
    bool is_signed_in() const;
    void sign_out_local();

    /** access token（空串 = 未登录）。Bearer 凭据，勿外泄 */
    QString access_token() const;

    // ---- 纯解析面（公开静态，零网络，单测直调）----

    /** 从错误体取 code：`{"error":{"code":...,"message":...}}`；缺省 "http_<code>" */
    static QString error_code_of(const QJsonObject& body, int http_status);

    /** 取错误消息文本（同上形状） */
    static QString error_message_of(const QJsonObject& body);

    /** 校验 access token 是否仍可用（到期前 60 s 视为过期，留出服务端时钟窗） */
    static bool token_fresh(const AccountIdentity& identity, qint64 now_ms);

signals:
    /** 验证码已发送（服务端对已知/未知邮箱逐字节同形，防枚举） */
    void code_sent();

    /** 登录/注册成功，身份已落盘 */
    void signed_in(const AccountIdentity& identity);

    /** 已登出（服务端撤销 + 本地凭据清空） */
    void signed_out();

    /** 资料已更新 */
    void profile_loaded(const AccountIdentity& identity);

    /** 会话列表（刷新自服务端） */
    void sessions_loaded(const QList<AccountSession>& sessions);

    /** 会话读取或注销失败；列表继续保留最近一次成功状态 */
    void sessions_failed(const QString& code, const QString& message);

    /** 设备列表：已绑定 + 待确认 */
    void devices_loaded(const QList<BoundDevice>& bound,
                        const QList<PendingDevice>& pending);
    void device_bind_request_created(const QString& request_id);
    void device_bind_request_failed(const QString& code,
                                    const QString& message);

    /** 换邮箱第一段已发出（原邮箱收到码） */
    void email_change_requested();

    /** 原邮箱码验证通过，验证码已发往目标邮箱（等待新邮箱码） */
    void email_change_new_code_requested();

    /** 换邮箱请求或验证码校验失败 */
    void email_change_failed(const QString& code, const QString& message);

    /** 换邮箱完成（falcon_id 不变） */
    void email_changed(const AccountIdentity& identity);

    /** 头像字节已写入 path */
    void avatar_saved(const QString& path);

    // ---- 好友 ----

    /** 好友请求已发起（201）。id 是请求 id */
    void friend_request_sent(const QString& request_id);

    /** 好友请求列表：incoming = 收到的，outgoing = 我发出的 */
    void friend_requests_loaded(const QList<CloudFriendRequest>& incoming,
                                const QList<CloudFriendRequest>& outgoing);

    /** 好友列表（含关系版本；多端按 version 轮询同步） */
    void friends_loaded(qint64 version, const QList<FriendUser>& friends);

    // ---- 分享组 ----

    /** 分享组已创建（201）。group 是服务端回的整行 */
    void group_created(const CloudShareGroup& group);

    /** 分享组列表（刷新自服务端） */
    void groups_loaded(const QList<CloudShareGroup>& groups);

    /** 成员已邀请（201） */
    void group_member_invited(const QString& falcon_id, const QString& state);

    /** 权限已更新（200）；permission_version 是新版本号 */
    void group_permissions_updated(qint64 permission_version);

    /** 密钥轮换第一步完成（201）：本端应据此生成新组密钥并包装给 recipients */
    void group_key_rotation_started(qint64 key_version,
                                    const QList<KeyWrapRecipient>& recipients);

    /** 密钥密文已回填（200）；distributed = 本次写入的设备数 */
    void group_key_wraps_distributed(qint64 distributed, bool effective);

    /** 取到当前生效组密钥副本（200） */
    void current_group_key_loaded(qint64 key_version, const QString& device_id,
                                  const QString& wrapped_key);

    /** 仅密钥轮换/分发/读取请求失败，避免其他账号请求串扰密钥状态。 */
    void group_key_operation_failed(const QString& operation,
                                    const QString& code,
                                    const QString& message);

    /** 任一动作失败。code 是服务端错误码（rate_limited / invalid_code /
        unauthorized / email_occupied / ...），空串 = 本地前置条件不满足 */
    void account_failed(const QString& code, const QString& message);

private:
    enum class Action {
        Code,
        VerifyCode,
        Refresh,
        Logout,
        Sessions,
        RevokeSession,
        Profile,
        Nickname,
        Devices,
        CreateDeviceBindRequest,
        ConfirmDevice,
        RevokeDevice,
        EmailChangeRequest,
        EmailChangeConfirm,
        AvatarUpload,
        AvatarFetch,
        // ---- 好友 ----
        FriendRequests,
        SendFriendRequest,
        AcceptFriendRequest,
        IgnoreFriendRequest,
        WithdrawFriendRequest,
        Friends,
        RemoveFriend,
        // ---- 分享组 ----
        Groups,
        CreateGroup,
        InviteGroupMember,
        AcceptGroupInvitation,
        RemoveGroupMember,
        SetGroupPermissions,
        RotateGroupKey,
        DistributeGroupKeyWraps,
        CurrentGroupKey,
        DeleteGroup,
    };

    void handle_reply(QNetworkReply* reply, Action action,
                      const QString& avatar_out_path);
    void send(Action action, const QString& path, const QByteArray& body,
               const QString& verb, bool authenticated,
               const QString& avatar_out_path = {});
    void persist_identity();
    void clear_local_session();

    static QList<AccountSession> sessions_from(const QJsonArray& rows);
    static QList<BoundDevice> bound_devices_from(const QJsonArray& rows);
    static QList<PendingDevice> pending_devices_from(const QJsonArray& rows);
    static AccountIdentity identity_from(const QJsonObject& obj,
                                         const AccountIdentity& fallback,
                                         qint64 expires_in);
    static QList<FriendUser> friend_users_from(const QJsonArray& rows);
    static QList<CloudGroupMember> group_members_from(const QJsonArray& rows);
    static QList<CloudFriendRequest> friend_requests_from(const QJsonArray& rows,
                                                       bool incoming);
    static QList<CloudShareGroup> share_groups_from(const QJsonArray& rows);
    static CloudShareGroup share_group_from(const QJsonObject& obj);
    static QList<KeyWrapRecipient> key_recipients_from(const QJsonArray& rows);

    QNetworkAccessManager* nam_ = nullptr;
    bool own_nam_ = false;
    QString server_url_;
    QString store_path_;
    AccountIdentity identity_;
    QString access_token_;
    QString refresh_token_;
};

} // namespace falcon::desktop
