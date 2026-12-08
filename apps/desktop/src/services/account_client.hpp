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

#include <QObject>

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
    QString state;
    qint64 confirmed_at_ms = 0;
};

/** 待确认的绑定请求（`GET /devices.pending`） */
struct PendingDevice {
    QString id;
    QString display_code;
    QString name;
    qint64 requested_at_ms = 0;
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
    void confirm_device(const QString& device_id);
    void revoke_device(const QString& device_id);

    // ---- 换邮箱（UI-ACC-006）----

    void request_email_change(const QString& new_email);
    void confirm_email_change(const QString& old_code, const QString& new_code);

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

    /** 设备列表：已绑定 + 待确认 */
    void devices_loaded(const QList<BoundDevice>& bound,
                        const QList<PendingDevice>& pending);

    /** 换邮箱第一段已发出（原邮箱收到码） */
    void email_change_requested();

    /** 换邮箱完成（falcon_id 不变） */
    void email_changed(const AccountIdentity& identity);

    /** 头像字节已写入 path */
    void avatar_saved(const QString& path);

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
        ConfirmDevice,
        RevokeDevice,
        EmailChangeRequest,
        EmailChangeConfirm,
        AvatarUpload,
        AvatarFetch,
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

    QNetworkAccessManager* nam_ = nullptr;
    bool own_nam_ = false;
    QString server_url_;
    QString store_path_;
    AccountIdentity identity_;
    QString access_token_;
    QString refresh_token_;
};

} // namespace falcon::desktop
