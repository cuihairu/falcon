/**
 * @file account_client.cpp
 * @brief 账号服务客户端实现（见 account_client.hpp 头部契约）
 *
 * 事件循环纪律：每个请求一个 QNetworkReply，finished 回调里统一收口
 * （读字节 / 解析 / 发信号），reply 一律 deleteLater——客户端永不持有
 * 未完成的 reply。回复解析按「动作枚举」分发，动作随 lambda 闭包携带，
 * 不靠 URL 嗅探（`/profile`、`/devices` 在 GET 与 PUT/DELETE 间复用）。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "account_client.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

namespace falcon::desktop {

namespace {

constexpr qint64 kTokenSkewMs = 60 * 1000;    // 到期前 60 s 视为过期
constexpr int kNetworkTimeoutMs = 30 * 1000;
constexpr char kStoreFileName[] = "account_identity.json";

QString default_store_path()
{
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return QDir(dir).filePath(QLatin1String(kStoreFileName));
}

QString content_type_for(const QString& path)
{
    const QString ext = QFileInfo(path).suffix().toLower();
    if (ext == "png") return "image/png";
    if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
    if (ext == "webp") return "image/webp";
    return "application/octet-stream";
}

/**
 * 把 JSON 里的标识读成十进制文本。
 *
 * accountd 的自增主键（sessions/devices/friendships/share_groups 的 id）是
 * `INTEGER PRIMARY KEY AUTOINCREMENT`，序列化成 JSON **数值**；而
 * QJsonValue::toString() 对数值返回空串——直接用会把整列 id 静默清空
 * （假服务器曾用字符串 id 掩盖此缺陷）。用户级 falcon_id 才是字符串。
 * 两种形态都经 QVariant 归一，测试对真假两形都钉。
 */
QString id_text(const QJsonValue& v)
{
    if (v.isString()) {
        return v.toString();
    }
    return v.toVariant().toString();
}

} // namespace

AccountClient::AccountClient(QObject* parent)
    : AccountClient(nullptr, parent)
{
}

AccountClient::AccountClient(QNetworkAccessManager* nam, QObject* parent)
    : QObject(parent)
    , nam_(nam)
    , own_nam_(nam == nullptr)
    , server_url_("http://127.0.0.1:8340")
    , store_path_(default_store_path())
{
    if (own_nam_) {
        nam_ = new QNetworkAccessManager(this);
    }
}

AccountClient::~AccountClient()
{
    // 自建的 nam 是 this 的子对象，随析构释放；注入的由调用方管理
}

void AccountClient::set_server_url(const QString& url)
{
    server_url_ = url;
    while (server_url_.endsWith(QLatin1Char('/'))) {
        server_url_.chop(1);
    }
}

QString AccountClient::server_url() const
{
    return server_url_;
}

void AccountClient::set_store_path(const QString& path)
{
    store_path_ = path;
}

QString AccountClient::store_path() const
{
    return store_path_;
}

QString AccountClient::access_token() const
{
    return access_token_;
}

// ---------------------------------------------------------------------------
// 本地凭据落盘 / 恢复
// ---------------------------------------------------------------------------

void AccountClient::persist_identity()
{
    if (store_path_.isEmpty()) {
        return;
    }
    QDir().mkpath(QFileInfo(store_path_).absolutePath());
    QJsonObject obj;
    obj["version"] = 1;
    obj["server"] = server_url_;
    obj["access_token"] = access_token_;
    obj["refresh_token"] = refresh_token_;
    obj["access_expires_at_ms"] = identity_.access_expires_at_ms;
    obj["falcon_id"] = identity_.falcon_id;
    obj["email"] = identity_.email;
    obj["nickname"] = identity_.nickname;
    obj["avatar_url"] = identity_.avatar_url;
    obj["email_verified"] = identity_.email_verified;

    // 原子写：先写 .tmp 再 rename，防崩溃半写
    const QString tmp = store_path_ + ".tmp";
    {
        QFile f(tmp);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return;
        }
        f.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
        f.flush();
    }
    QFile::remove(store_path_);
    QFile::rename(tmp, store_path_);
}

bool AccountClient::restore_local_session()
{
    QFile f(store_path_);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
        return false;
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return false;
    }
    const QJsonObject obj = doc.object();
    identity_.falcon_id = obj.value("falcon_id").toString();
    identity_.email = obj.value("email").toString();
    identity_.nickname = obj.value("nickname").toString();
    identity_.avatar_url = obj.value("avatar_url").toString();
    identity_.email_verified = obj.value("email_verified").toBool();
    identity_.access_expires_at_ms = obj.value("access_expires_at_ms").toVariant().toLongLong();
    access_token_ = obj.value("access_token").toString();
    refresh_token_ = obj.value("refresh_token").toString();
    if (identity_.falcon_id.isEmpty() || refresh_token_.isEmpty()) {
        identity_ = AccountIdentity{};
        access_token_.clear();
        refresh_token_.clear();
        return false;
    }
    return true;
}

void AccountClient::clear_local_session()
{
    identity_ = AccountIdentity{};
    access_token_.clear();
    refresh_token_.clear();
    if (!store_path_.isEmpty()) {
        QFile::remove(store_path_);
    }
}

AccountIdentity AccountClient::identity() const
{
    return identity_;
}

bool AccountClient::is_signed_in() const
{
    return !identity_.falcon_id.isEmpty() && !refresh_token_.isEmpty();
}

void AccountClient::sign_out_local()
{
    clear_local_session();
    emit signed_out();
}

// ---------------------------------------------------------------------------
// 纯解析面
// ---------------------------------------------------------------------------

QString AccountClient::error_code_of(const QJsonObject& body, int http_status)
{
    const QJsonObject err = body.value("error").toObject();
    const QString code = err.value("code").toString();
    if (!code.isEmpty()) {
        return code;
    }
    return QString("http_%1").arg(http_status);
}

QString AccountClient::error_message_of(const QJsonObject& body)
{
    const QJsonObject err = body.value("error").toObject();
    const QString msg = err.value("message").toString();
    if (!msg.isEmpty()) {
        return msg;
    }
    return body.value("message").toString();
}

bool AccountClient::token_fresh(const AccountIdentity& identity, qint64 now_ms)
{
    if (identity.access_expires_at_ms <= 0) {
        return true;    // 未知期限不拦截
    }
    return identity.access_expires_at_ms - now_ms > kTokenSkewMs;
}

AccountIdentity AccountClient::identity_from(const QJsonObject& obj,
                                             const AccountIdentity& fallback,
                                             qint64 expires_in)
{
    AccountIdentity out = fallback;
    auto take = [&obj](const char* key, QString& field) {
        if (obj.contains(QLatin1String(key))) {
            field = obj.value(QLatin1String(key)).toString();
        }
    };
    take("falcon_id", out.falcon_id);
    take("email", out.email);
    take("nickname", out.nickname);
    take("avatar_url", out.avatar_url);
    if (obj.contains(QLatin1String("email_verified"))) {
        out.email_verified = obj.value(QLatin1String("email_verified")).toBool();
    }
    if (expires_in > 0) {
        out.access_expires_at_ms =
            QDateTime::currentMSecsSinceEpoch() + expires_in * 1000;
    }
    return out;
}

QList<AccountSession> AccountClient::sessions_from(const QJsonArray& rows)
{
    QList<AccountSession> out;
    for (const auto& v : rows) {
        const QJsonObject o = v.toObject();
        AccountSession s;
        s.id = id_text(o.value(QLatin1String("id")));
        const QJsonObject device = o.value(QLatin1String("device")).toObject();
        s.device_id = id_text(device.value(QLatin1String("id")));
        s.device_name = device.value(QLatin1String("name")).toString();
        s.current = o.value(QLatin1String("current")).toBool();
        s.created_at_ms = o.value(QLatin1String("created_at")).toVariant().toLongLong();
        s.last_seen_at_ms = o.value(QLatin1String("last_seen_at")).toVariant().toLongLong();
        if (!s.id.isEmpty()) {
            out.append(s);
        }
    }
    return out;
}

QList<BoundDevice> AccountClient::bound_devices_from(const QJsonArray& rows)
{
    QList<BoundDevice> out;
    for (const auto& v : rows) {
        const QJsonObject o = v.toObject();
        BoundDevice d;
        d.id = id_text(o.value(QLatin1String("id")));
        d.name = o.value(QLatin1String("name")).toString();
        d.fingerprint = o.value(QLatin1String("fingerprint")).toString();
        d.x25519_pub = o.value(QLatin1String("x25519_pub")).toString();
        d.state = o.value(QLatin1String("state")).toString();
        d.confirmed_at_ms = o.value(QLatin1String("confirmed_at")).toVariant().toLongLong();
        if (!d.id.isEmpty()) {
            out.append(d);
        }
    }
    return out;
}

QList<PendingDevice> AccountClient::pending_devices_from(const QJsonArray& rows)
{
    QList<PendingDevice> out;
    for (const auto& v : rows) {
        const QJsonObject o = v.toObject();
        PendingDevice d;
        d.id = id_text(o.value(QLatin1String("id")));
        d.display_code = o.value(QLatin1String("display_code")).toString();
        d.name = o.value(QLatin1String("name")).toString();
        d.x25519_pub = o.value(QLatin1String("x25519_pub")).toString();
        d.requested_at_ms = o.value(QLatin1String("requested_at")).toVariant().toLongLong();
        if (!d.id.isEmpty()) {
            out.append(d);
        }
    }
    return out;
}

QList<FriendUser> AccountClient::friend_users_from(const QJsonArray& rows)
{
    QList<FriendUser> out;
    for (const auto& v : rows) {
        const QJsonObject o = v.toObject();
        FriendUser f;
        f.falcon_id = id_text(o.value(QLatin1String("falcon_id")));
        f.nickname = o.value(QLatin1String("nickname")).toString();
        f.online = o.value(QLatin1String("online")).toBool();
        if (!f.falcon_id.isEmpty()) {
            out.append(f);
        }
    }
    return out;
}

QList<CloudFriendRequest> AccountClient::friend_requests_from(const QJsonArray& rows,
                                                           bool incoming)
{
    QList<CloudFriendRequest> out;
    for (const auto& v : rows) {
        const QJsonObject o = v.toObject();
        CloudFriendRequest r;
        r.id = id_text(o.value(QLatin1String("id")));
        r.incoming = incoming;
        // 收到请求时对方在 from_ 里，我发出的在 to_ 里
        const QJsonObject user =
            o.value(QLatin1String(incoming ? "from" : "to")).toObject();
        r.falcon_id = id_text(user.value(QLatin1String("falcon_id")));
        r.nickname = user.value(QLatin1String("nickname")).toString();
        r.created_at_ms = o.value(QLatin1String("created_at")).toVariant().toLongLong();
        if (!r.id.isEmpty()) {
            out.append(r);
        }
    }
    return out;
}

QList<CloudShareGroup> AccountClient::share_groups_from(const QJsonArray& rows)
{
    QList<CloudShareGroup> out;
    for (const auto& v : rows) {
        const CloudShareGroup g = share_group_from(v.toObject());
        if (!g.id.isEmpty()) {
            out.append(g);
        }
    }
    return out;
}

CloudShareGroup AccountClient::share_group_from(const QJsonObject& obj)
{
    CloudShareGroup g;
    g.id = id_text(obj.value(QLatin1String("id")));
    g.name = obj.value(QLatin1String("name")).toString();
    g.role = obj.value(QLatin1String("role")).toString();
    g.state = obj.value(QLatin1String("state")).toString();
    g.permission_version =
        obj.value(QLatin1String("permission_version")).toVariant().toLongLong();
    g.key_version = obj.value(QLatin1String("key_version")).toVariant().toLongLong();
    g.key_version_seen = obj.value(QLatin1String("key_version_seen")).toVariant().toLongLong();
    const QJsonValue permissions_value = obj.value(QLatin1String("permissions"));
    if (permissions_value.isObject()) {
        const QJsonObject permissions = permissions_value.toObject();
        g.has_permissions = true;
        g.files_allowed = permissions.value(QLatin1String("files")).toBool();
        g.downloads_allowed = permissions.value(QLatin1String("downloads")).toBool();
        g.dictionary_allowed = permissions.value(QLatin1String("dictionary")).toBool();
    }
    g.members = group_members_from(obj.value(QLatin1String("members")).toArray());
    return g;
}

QList<CloudGroupMember> AccountClient::group_members_from(const QJsonArray& rows)
{
    QList<CloudGroupMember> members;
    for (const auto& value : rows) {
        const QJsonObject obj = value.toObject();
        CloudGroupMember member;
        member.falcon_id = id_text(obj.value(QLatin1String("falcon_id")));
        member.nickname = obj.value(QLatin1String("nickname")).toString();
        member.role = obj.value(QLatin1String("role")).toString();
        member.state = obj.value(QLatin1String("state")).toString();
        const QJsonArray devices = obj.value(QLatin1String("devices")).toArray();
        for (const auto& device_value : devices) {
            const QJsonObject device = device_value.toObject();
            const QString name = device.value(QLatin1String("name")).toString();
            if (!name.isEmpty()) {
                member.devices.append(name);
            }
        }
        if (!member.falcon_id.isEmpty()) {
            members.append(member);
        }
    }
    return members;
}

QList<KeyWrapRecipient> AccountClient::key_recipients_from(const QJsonArray& rows)
{
    QList<KeyWrapRecipient> out;
    for (const auto& v : rows) {
        const QJsonObject o = v.toObject();
        KeyWrapRecipient r;
        r.device_id = id_text(o.value(QLatin1String("device_id")));
        r.x25519_pub = o.value(QLatin1String("x25519_pub")).toString();
        if (!r.device_id.isEmpty()) {
            out.append(r);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// 动作入口
// ---------------------------------------------------------------------------

void AccountClient::request_code(const QString& email, const QString& purpose)
{
    QJsonObject body;
    body["email"] = email;
    body["purpose"] = purpose;
    send(Action::Code, "/api/v1/auth/code",
         QJsonDocument(body).toJson(QJsonDocument::Compact), "POST", false);
}

void AccountClient::verify_code(const QString& email, const QString& code,
                                const QString& purpose)
{
    QJsonObject body;
    body["email"] = email;
    body["code"] = code;
    body["purpose"] = purpose;
    send(Action::VerifyCode, "/api/v1/auth/verify-code",
         QJsonDocument(body).toJson(QJsonDocument::Compact), "POST", false);
}

void AccountClient::refresh_session()
{
    if (refresh_token_.isEmpty()) {
        emit account_failed("no_refresh_token", QStringLiteral("not signed in"));
        return;
    }
    QJsonObject body;
    body["refresh_token"] = refresh_token_;
    send(Action::Refresh, "/api/v1/auth/refresh",
         QJsonDocument(body).toJson(QJsonDocument::Compact), "POST", false);
}

void AccountClient::logout()
{
    send(Action::Logout, "/api/v1/auth/logout", "{}", "POST", true);
}

void AccountClient::fetch_sessions()
{
    send(Action::Sessions, "/api/v1/sessions", {}, "GET", true);
}

void AccountClient::revoke_session(const QString& session_id)
{
    send(Action::RevokeSession, "/api/v1/sessions/" + session_id, {},
         "DELETE", true);
}

void AccountClient::fetch_profile()
{
    send(Action::Profile, "/api/v1/profile", {}, "GET", true);
}

void AccountClient::set_nickname(const QString& nickname)
{
    QJsonObject body;
    body["nickname"] = nickname;
    send(Action::Nickname, "/api/v1/profile",
         QJsonDocument(body).toJson(QJsonDocument::Compact), "PUT", true);
}

void AccountClient::upload_avatar(const QString& file_path)
{
    QFile f(file_path);
    if (!f.open(QIODevice::ReadOnly)) {
        emit account_failed("local_io", QStringLiteral("cannot read avatar file"));
        return;
    }
    const QByteArray bytes = f.readAll();
    f.close();
    if (bytes.isEmpty() || bytes.size() > 256 * 1024) {
        emit account_failed("invalid_request",
                            QStringLiteral("avatar must be 1..256KB"));
        return;
    }
    QNetworkRequest req(QUrl(server_url_ + "/api/v1/profile/avatar"));
    req.setHeader(QNetworkRequest::ContentTypeHeader, content_type_for(file_path));
    req.setRawHeader("Authorization", "Bearer " + access_token_.toUtf8());
    req.setTransferTimeout(kNetworkTimeoutMs);
    QNetworkReply* reply = nam_->put(req, bytes);
    QTimer::singleShot(kNetworkTimeoutMs, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply]() { handle_reply(reply, Action::AvatarUpload, {}); });
}

void AccountClient::fetch_avatar(const QString& out_file_path)
{
    send(Action::AvatarFetch, "/api/v1/profile/avatar", {}, "GET", true,
         out_file_path);
}

void AccountClient::fetch_devices()
{
    send(Action::Devices, "/api/v1/devices", {}, "GET", true);
}

void AccountClient::request_device_bind(const QString& name,
                                        const QString& display_code,
                                        const QString& signing_pub,
                                        const QString& x25519_pub)
{
    if (!is_signed_in() || identity_.falcon_id.isEmpty()) {
        emit account_failed(QStringLiteral("unauthorized"),
                            QStringLiteral("请先登录账号再绑定此设备"));
        return;
    }
    QJsonObject body;
    body[QStringLiteral("falcon_id")] = identity_.falcon_id;
    body[QStringLiteral("name")] = name;
    body[QStringLiteral("display_code")] = display_code;
    body[QStringLiteral("signing_pub")] = signing_pub;
    body[QStringLiteral("x25519_pub")] = x25519_pub;
    send(Action::CreateDeviceBindRequest, "/api/v1/devices/bind-requests",
         QJsonDocument(body).toJson(QJsonDocument::Compact), "POST", false);
}

void AccountClient::confirm_device(const QString& device_id)
{
    send(Action::ConfirmDevice, "/api/v1/devices/" + device_id + "/confirm",
         "{}", "POST", true);
}

void AccountClient::revoke_device(const QString& device_id)
{
    send(Action::RevokeDevice, "/api/v1/devices/" + device_id, {}, "DELETE",
         true);
}

void AccountClient::request_email_change(const QString& new_email)
{
    QJsonObject body;
    body["new_email"] = new_email;
    send(Action::EmailChangeRequest, "/api/v1/auth/email-change/request",
         QJsonDocument(body).toJson(QJsonDocument::Compact), "POST", true);
}

void AccountClient::confirm_email_change(const QString& old_code,
                                         const QString& new_code)
{
    QJsonObject body;
    body["old_code"] = old_code;
    body["new_code"] = new_code;
    send(Action::EmailChangeConfirm, "/api/v1/auth/email-change/confirm",
         QJsonDocument(body).toJson(QJsonDocument::Compact), "POST", true);
}

// ---- 好友（UI-SOC-001）----

void AccountClient::send_friend_request(const QString& target_falcon_id)
{
    if (target_falcon_id.trimmed().isEmpty()) {
        emit account_failed("invalid_request", QStringLiteral("falcon_id required"));
        return;
    }
    QJsonObject body;
    body["target_falcon_id"] = target_falcon_id.trimmed();
    send(Action::SendFriendRequest, "/api/v1/friends/requests",
         QJsonDocument(body).toJson(QJsonDocument::Compact), "POST", true);
}

void AccountClient::fetch_friend_requests()
{
    send(Action::FriendRequests, "/api/v1/friends/requests", {}, "GET", true);
}

void AccountClient::accept_friend_request(const QString& request_id)
{
    send(Action::AcceptFriendRequest,
         "/api/v1/friends/requests/" + request_id + "/accept",
         QJsonDocument(QJsonObject()).toJson(QJsonDocument::Compact), "POST", true);
}

void AccountClient::ignore_friend_request(const QString& request_id)
{
    send(Action::IgnoreFriendRequest,
         "/api/v1/friends/requests/" + request_id + "/ignore",
         QJsonDocument(QJsonObject()).toJson(QJsonDocument::Compact), "POST", true);
}

void AccountClient::withdraw_friend_request(const QString& request_id)
{
    send(Action::WithdrawFriendRequest,
         "/api/v1/friends/requests/" + request_id, {}, "DELETE", true);
}

void AccountClient::fetch_friends()
{
    send(Action::Friends, "/api/v1/friends", {}, "GET", true);
}

void AccountClient::remove_friend(const QString& falcon_id)
{
    // falcon_id 是用户级标识（非整数），仍做一次最小化路径转义兜底
    send(Action::RemoveFriend,
         "/api/v1/friends/" + QUrl::toPercentEncoding(falcon_id.trimmed()),
         {}, "DELETE", true);
}

// ---- 分享组（UI-SOC-003/004/005/006 服务面）----

void AccountClient::create_group(const QString& name)
{
    if (name.trimmed().isEmpty()) {
        emit account_failed("invalid_request", QStringLiteral("group name required"));
        return;
    }
    QJsonObject body;
    body["name"] = name.trimmed();
    send(Action::CreateGroup, "/api/v1/groups",
         QJsonDocument(body).toJson(QJsonDocument::Compact), "POST", true);
}

void AccountClient::fetch_groups()
{
    send(Action::Groups, "/api/v1/groups", {}, "GET", true);
}

void AccountClient::invite_group_member(const QString& group_id,
                                         const QString& falcon_id)
{
    QJsonObject body;
    body["falcon_id"] = falcon_id.trimmed();
    send(Action::InviteGroupMember, "/api/v1/groups/" + group_id + "/members",
         QJsonDocument(body).toJson(QJsonDocument::Compact), "POST", true);
}

void AccountClient::accept_group_invitation(const QString& group_id)
{
    send(Action::AcceptGroupInvitation,
         "/api/v1/groups/invitations/" + group_id + "/accept",
         QJsonDocument(QJsonObject()).toJson(QJsonDocument::Compact), "POST", true);
}

void AccountClient::remove_group_member(const QString& group_id,
                                         const QString& falcon_id)
{
    send(Action::RemoveGroupMember, "/api/v1/groups/" + group_id + "/members/" +
                                        QUrl::toPercentEncoding(falcon_id.trimmed()),
         {}, "DELETE", true);
}

void AccountClient::set_group_permissions(const QString& group_id, bool files,
                                           bool downloads, bool dictionary)
{
    QJsonObject body;
    body["files"] = files;
    body["downloads"] = downloads;
    body["dictionary"] = dictionary;
    send(Action::SetGroupPermissions, "/api/v1/groups/" + group_id + "/permissions",
         QJsonDocument(body).toJson(QJsonDocument::Compact), "PUT", true);
}

void AccountClient::rotate_group_key(const QString& group_id,
                                     const QString& device_id)
{
    bool id_ok = false;
    const qlonglong numeric_device_id = device_id.toLongLong(&id_ok);
    if (group_id.isEmpty() || !id_ok || numeric_device_id <= 0) {
        emit group_key_operation_failed(
            QStringLiteral("rotate"), QStringLiteral("invalid_request"),
            QStringLiteral("分享组 ID 或本机设备 ID 无效"));
        return;
    }
    QJsonObject body;
    body[QStringLiteral("device_id")] =
        static_cast<qint64>(numeric_device_id);
    send(Action::RotateGroupKey, "/api/v1/groups/" + group_id + "/keys",
         QJsonDocument(body).toJson(QJsonDocument::Compact), "POST", true);
}

void AccountClient::distribute_group_key_wraps(
    const QString& group_id, qint64 version,
    const QString& rotation_device_id,
    const QList<std::pair<QString, QString>>& wraps)
{
    QJsonArray arr;
    for (const auto& w : wraps) {
        bool id_ok = false;
        const qlonglong device_id = w.first.toLongLong(&id_ok);
        if (!id_ok || device_id <= 0 || w.second.isEmpty()) {
            emit group_key_operation_failed(
                QStringLiteral("distribute"), QStringLiteral("invalid_request"),
                QStringLiteral("设备 ID 或密钥包装无效"));
            return;
        }
        QJsonObject o;
        o["device_id"] = static_cast<qint64>(device_id);
        o["wrapped_key"] = w.second;
        arr.append(o);
    }
    QJsonObject body;
    body["wraps"] = arr;
    bool leader_ok = false;
    const qlonglong leader_device_id =
        rotation_device_id.toLongLong(&leader_ok);
    if (!leader_ok || leader_device_id <= 0) {
        emit group_key_operation_failed(
            QStringLiteral("distribute"), QStringLiteral("invalid_request"),
            QStringLiteral("轮换发起设备 ID 无效"));
        return;
    }
    body[QStringLiteral("rotation_device_id")] =
        static_cast<qint64>(leader_device_id);
    send(Action::DistributeGroupKeyWraps,
         "/api/v1/groups/" + group_id + "/keys/" + QString::number(version) + "/wraps",
         QJsonDocument(body).toJson(QJsonDocument::Compact), "POST", true);
}

void AccountClient::fetch_current_group_key(const QString& group_id,
                                            const QString& device_id)
{
    QString path = "/api/v1/groups/" + group_id + "/keys/current";
    if (!device_id.isEmpty()) {
        path += "?device_id=" +
                QString::fromLatin1(QUrl::toPercentEncoding(device_id));
    }
    send(Action::CurrentGroupKey, path, {}, "GET", true);
}

void AccountClient::delete_group(const QString& group_id)
{
    send(Action::DeleteGroup, "/api/v1/groups/" + group_id, {}, "DELETE", true);
}

// ---------------------------------------------------------------------------
// 网络发送 + 统一收口
// ---------------------------------------------------------------------------

void AccountClient::send(Action action, const QString& path,
                         const QByteArray& body, const QString& verb,
                         bool authenticated, const QString& avatar_out_path)
{
    QNetworkRequest req(QUrl(server_url_ + path));
    if (authenticated) {
        req.setRawHeader("Authorization", "Bearer " + access_token_.toUtf8());
    }
    req.setTransferTimeout(kNetworkTimeoutMs);
    QNetworkReply* reply =
        nam_->sendCustomRequest(req, verb.toUtf8(), body);
    QTimer::singleShot(kNetworkTimeoutMs, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, action, avatar_out_path]() {
                handle_reply(reply, action, avatar_out_path);
            });
}

void AccountClient::handle_reply(QNetworkReply* reply, Action action,
                                 const QString& avatar_out_path)
{
    const QByteArray raw = reply->readAll();
    const bool transport_error = reply->error() != QNetworkReply::NoError;
    const int status =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QString error_string = reply->errorString();
    reply->deleteLater();
    const auto emit_action_failure = [this, action](const QString& code,
                                                    const QString& message) {
        switch (action) {
        case Action::RotateGroupKey:
            emit group_key_operation_failed(QStringLiteral("rotate"), code,
                                            message);
            break;
        case Action::DistributeGroupKeyWraps:
            emit group_key_operation_failed(QStringLiteral("distribute"), code,
                                            message);
            break;
        case Action::CurrentGroupKey:
            emit group_key_operation_failed(QStringLiteral("fetch"), code,
                                            message);
            break;
        case Action::CreateDeviceBindRequest:
            emit device_bind_request_failed(code, message);
            break;
        default:
            break;
        }
    };

    // Qt 对 HTTP 4xx/5xx 也会置 reply->error()（ProtocolUnknown），但响应
    // 已完整到达、状态码可读——不能据此提前判网络失败。仅当完全没有 HTTP
    // 响应头（status==0）且确有传输错误时才按网络失败处理。
    if (status == 0) {
        const QString message = transport_error
            ? error_string : QStringLiteral("empty response");
        emit_action_failure(QStringLiteral("network"), message);
        if (action == Action::Sessions || action == Action::RevokeSession) {
            emit sessions_failed(
                QStringLiteral("network"), message);
        }
        if (action == Action::EmailChangeRequest
            || action == Action::EmailChangeConfirm) {
            emit email_change_failed(QStringLiteral("network"), message);
        }
        emit account_failed(QStringLiteral("network"), message);
        return;
    }

    // 鉴权面失效：会话被撤销 / refresh 重放（服务端撤销整条旋转链）。
    // 本地凭据一律清空并强制重登——这是失窃检测的客户端落点。
    if (status == 401) {
        emit_action_failure(QStringLiteral("unauthorized"),
                            QStringLiteral("账号会话已失效，请重新登录"));
        clear_local_session();
        emit signed_out();
        return;
    }

    QJsonParseError perr;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &perr);
    const bool json_ok =
        perr.error == QJsonParseError::NoError && doc.isObject();
    const QJsonObject obj = json_ok ? doc.object() : QJsonObject();

    if (status < 200 || status >= 300) {
        const QString code = error_code_of(obj, status);
        const QString message = error_message_of(obj);
        emit_action_failure(code, message);
        if (action == Action::Sessions || action == Action::RevokeSession) {
            emit sessions_failed(code, message);
        }
        if (action == Action::EmailChangeRequest
            || action == Action::EmailChangeConfirm) {
            emit email_change_failed(code, message);
        }
        emit account_failed(code, message);
        return;
    }

    switch (action) {
    case Action::Code:
        emit code_sent();
        return;

    case Action::VerifyCode: {
        const qint64 expires_in = obj.value(QLatin1String("expires_in")).toVariant().toLongLong();
        access_token_ = obj.value(QLatin1String("access_token")).toString();
        const QString rt = obj.value(QLatin1String("refresh_token")).toString();
        if (!rt.isEmpty()) {
            refresh_token_ = rt;
        }
        identity_ = identity_from(obj.value(QLatin1String("user")).toObject(),
                                  identity_, expires_in);
        persist_identity();
        emit signed_in(identity_);
        return;
    }

    case Action::Refresh: {
        // 旋转后的 refresh 立即覆盖落盘（服务端明文：单次有效）
        const QString rt = obj.value(QLatin1String("refresh_token")).toString();
        if (rt.isEmpty()) {
            emit account_failed("protocol",
                                QStringLiteral("rotated refresh missing"));
            return;
        }
        const QString at = obj.value(QLatin1String("access_token")).toString();
        if (!at.isEmpty()) {
            access_token_ = at;
        }
        refresh_token_ = rt;
        identity_ = identity_from(
            {}, identity_,
            obj.value(QLatin1String("expires_in")).toVariant().toLongLong());
        persist_identity();
        emit signed_in(identity_);
        return;
    }

    case Action::Logout:
        // 204 无体；无论体形如何，登出即清本地
        clear_local_session();
        emit signed_out();
        return;

    case Action::Sessions:
        if (!json_ok
            || !obj.value(QLatin1String("sessions")).isArray()) {
            const QString message = QStringLiteral("invalid sessions response");
            emit sessions_failed(QStringLiteral("protocol"), message);
            emit account_failed(QStringLiteral("protocol"), message);
            return;
        }
        emit sessions_loaded(
            sessions_from(obj.value(QLatin1String("sessions")).toArray()));
        return;

    case Action::RevokeSession:
        // 204：踢除后刷新列表（含当前会话被踢 → 服务端已撤销，
        // 下次鉴权面 401 会走强制重登）
        fetch_sessions();
        return;

    case Action::Profile:
        identity_ = identity_from(obj, identity_, 0);
        persist_identity();
        emit profile_loaded(identity_);
        return;

    case Action::Nickname:
        identity_ = identity_from(obj, identity_, 0);
        persist_identity();
        emit profile_loaded(identity_);
        return;

    case Action::AvatarUpload:
        if (obj.contains(QLatin1String("avatar_url"))) {
            identity_.avatar_url =
                obj.value(QLatin1String("avatar_url")).toString();
        }
        persist_identity();
        emit profile_loaded(identity_);
        return;

    case Action::AvatarFetch: {
        if (!avatar_out_path.isEmpty()) {
            QFile out(avatar_out_path);
            if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                emit account_failed("local_io",
                                    QStringLiteral("cannot write avatar file"));
                return;
            }
            out.write(raw);
            out.flush();
        }
        emit avatar_saved(avatar_out_path);
        return;
    }

    case Action::Devices:
        emit devices_loaded(
            bound_devices_from(obj.value(QLatin1String("devices")).toArray()),
            pending_devices_from(obj.value(QLatin1String("pending")).toArray()));
        return;

    case Action::CreateDeviceBindRequest:
        if (const QString request_id =
                id_text(obj.value(QLatin1String("request_id")));
            request_id.isEmpty()) {
            emit device_bind_request_failed(
                QStringLiteral("protocol"),
                QStringLiteral("绑定请求响应缺少 request_id"));
            return;
        } else {
            emit device_bind_request_created(request_id);
        }
        fetch_devices();
        return;

    case Action::ConfirmDevice:
    case Action::RevokeDevice:
        // 204 / 200：确认或解绑后刷新设备列表（服务端是唯一事实源）
        fetch_devices();
        return;

    case Action::EmailChangeRequest:
        emit email_change_requested();
        return;

    case Action::EmailChangeConfirm:
        if (status == 202) {
            emit email_change_new_code_requested();
            return;
        }
        if (status != 200) {
            const QString message = QStringLiteral("unexpected email change response");
            emit email_change_failed(QStringLiteral("protocol"), message);
            emit account_failed(QStringLiteral("protocol"), message);
            return;
        }
        identity_ = identity_from(obj, identity_, 0);
        persist_identity();
        emit email_changed(identity_);
        return;

    // ---- 好友 ----

    case Action::FriendRequests:
        emit friend_requests_loaded(
            friend_requests_from(obj.value(QLatin1String("incoming")).toArray(), true),
            friend_requests_from(obj.value(QLatin1String("outgoing")).toArray(), false));
        return;

    case Action::SendFriendRequest:
        emit friend_request_sent(id_text(obj.value(QLatin1String("request_id"))));
        fetch_friend_requests();
        return;

    case Action::AcceptFriendRequest:
        // 201/200：接受后双方关系版本 +1，重拉好友与请求（服务端是事实源）
        fetch_friends();
        fetch_friend_requests();
        return;

    case Action::IgnoreFriendRequest:
    case Action::WithdrawFriendRequest:
        fetch_friend_requests();
        return;

    case Action::Friends:
        emit friends_loaded(
            obj.value(QLatin1String("version")).toVariant().toLongLong(),
            friend_users_from(obj.value(QLatin1String("friends")).toArray()));
        return;

    case Action::RemoveFriend:
        fetch_friends();
        return;

    // ---- 分享组 ----

    case Action::Groups:
        emit groups_loaded(
            share_groups_from(obj.value(QLatin1String("groups")).toArray()));
        return;

    case Action::CreateGroup:
        emit group_created(share_group_from(obj));
        fetch_groups();
        return;

    case Action::InviteGroupMember: {
        const QJsonObject member = obj.value(QLatin1String("member")).toObject();
        emit group_member_invited(
            id_text(member.value(QLatin1String("falcon_id"))),
            member.value(QLatin1String("state")).toString());
        fetch_groups();
        return;
    }

    case Action::AcceptGroupInvitation:
    case Action::RemoveGroupMember:
    case Action::DeleteGroup:
        // 204 / 200：成员或组变更后重拉列表（服务端是事实源）
        fetch_groups();
        return;

    case Action::SetGroupPermissions:
        emit group_permissions_updated(
            obj.value(QLatin1String("permission_version")).toVariant().toLongLong());
        return;

    case Action::RotateGroupKey:
        emit group_key_rotation_started(
            obj.value(QLatin1String("key_version")).toVariant().toLongLong(),
            key_recipients_from(obj.value(QLatin1String("recipients")).toArray()));
        return;

    case Action::DistributeGroupKeyWraps:
        emit group_key_wraps_distributed(
            obj.value(QLatin1String("distributed")).toVariant().toLongLong(),
            obj.value(QLatin1String("effective")).toBool(false));
        return;

    case Action::CurrentGroupKey:
        emit current_group_key_loaded(
            obj.value(QLatin1String("key_version")).toVariant().toLongLong(),
            id_text(obj.value(QLatin1String("device_id"))),
            obj.value(QLatin1String("wrapped_key")).toString());
        return;
    }

    emit account_failed("protocol", QStringLiteral("unhandled action"));
}

} // namespace falcon::desktop
