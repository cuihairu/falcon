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
        s.id = o.value(QLatin1String("id")).toString();
        const QJsonObject device = o.value(QLatin1String("device")).toObject();
        s.device_id = device.value(QLatin1String("id")).toString();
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
        d.id = o.value(QLatin1String("id")).toString();
        d.name = o.value(QLatin1String("name")).toString();
        d.fingerprint = o.value(QLatin1String("fingerprint")).toString();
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
        d.id = o.value(QLatin1String("id")).toString();
        d.display_code = o.value(QLatin1String("display_code")).toString();
        d.name = o.value(QLatin1String("name")).toString();
        d.requested_at_ms = o.value(QLatin1String("requested_at")).toVariant().toLongLong();
        if (!d.id.isEmpty()) {
            out.append(d);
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

    // Qt 对 HTTP 4xx/5xx 也会置 reply->error()（ProtocolUnknown），但响应
    // 已完整到达、状态码可读——不能据此提前判网络失败。仅当完全没有 HTTP
    // 响应头（status==0）且确有传输错误时才按网络失败处理。
    if (status == 0) {
        emit account_failed("network",
                            transport_error ? error_string
                                            : QStringLiteral("empty response"));
        return;
    }

    // 鉴权面失效：会话被撤销 / refresh 重放（服务端撤销整条旋转链）。
    // 本地凭据一律清空并强制重登——这是失窃检测的客户端落点。
    if (status == 401) {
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
        emit account_failed(error_code_of(obj, status),
                            error_message_of(obj));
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

    case Action::ConfirmDevice:
    case Action::RevokeDevice:
        // 204 / 200：确认或解绑后刷新设备列表（服务端是唯一事实源）
        fetch_devices();
        return;

    case Action::EmailChangeRequest:
        emit email_change_requested();
        return;

    case Action::EmailChangeConfirm:
        identity_ = identity_from(obj, identity_, 0);
        persist_identity();
        emit email_changed(identity_);
        return;
    }

    emit account_failed("protocol", QStringLiteral("unhandled action"));
}

} // namespace falcon::desktop
