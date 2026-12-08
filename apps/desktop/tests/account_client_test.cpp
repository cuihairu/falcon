/**
 * @file account_client_test.cpp
 * @brief AccountClient 回环测试（真实 QTcpServer 假 accountd + 真实 QNetworkAccessManager）
 *
 * 覆盖 ACC-SRV-004 桌面账号客户端的契约面（docs/design/account-service.md §5）：
 * - 邮箱验证码注册/登录换取令牌（verify-code → signed_in + 本地落盘）
 * - 错误信封解包（{"error":{"code","message"}} → account_failed(code, msg)）
 * - 鉴权面 Bearer = access_token（非 falcon_id）
 * - 401 强制重登（清本地凭据 + signed_out）
 * - refresh 旋转（旧 refresh 单次有效，新值立即落盘）
 * - 会话列表 / 踢除后重拉
 * - GET /profile 与 PUT /profile 同路径不同动词分发（Action 枚举回归钉子）
 * - 设备列表（bound + pending）/ 确认 / 解绑后重拉
 * - 换邮箱两段（request → confirm）
 * - 头像上传（字节 + Content-Type）与下载落盘
 * - 本地凭据 restore 往返
 *
 * 事件循环纪律：QTcpSocket::waitForReadyRead 不处理事件，同线程服务器端永不触发
 * 会死锁——所有等待一律 processEvents 驱动（与 ipc_server_test 同纪律）。
 *
 * 假服务器只实现 HTTP/1.1 请求行 + Content-Length 体，Connection: close 应答。
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "services/account_client.hpp"
#include "support/fake_accountd.hpp"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLatin1String>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QString>
#include <QTemporaryDir>

#include <functional>
#include <memory>

using falcon::desktop::AccountClient;
using falcon::desktop::AccountIdentity;

namespace {

// 事件循环自旋与假 accountd 与账号页测试共用（见 support/fake_accountd.hpp）
using falcon::desktop::test::FakeAccountd;
using falcon::desktop::test::RecordedRequest;
using falcon::desktop::test::ScriptResult;
using falcon::desktop::test::spin_until;


// JSON 构造小工具与假 accountd 共用（support/fake_accountd.hpp）
using falcon::desktop::test::error_result;
using falcon::desktop::test::json_result;
using falcon::desktop::test::user_object;
using falcon::desktop::test::verify_ok;


// ---------------------------------------------------------------------------
// 测试 fixture：每个用例独立 QTemporaryDir + FakeAccountd + 注入 NAM 的 client
// ---------------------------------------------------------------------------

class AccountClientTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(server_.start());
        client_ = std::make_unique<AccountClient>(&nam_);
        client_->set_server_url(server_.url());
        client_->set_store_path(QDir(temp_dir_.path()).filePath("account_identity.json"));
    }

    void TearDown() override
    {
        client_.reset();
        server_.close();
    }

    // 等待某个信号触发一次（predicate 由测试自定义捕获状态）
    FakeAccountd server_;
    QNetworkAccessManager nam_;
    std::unique_ptr<AccountClient> client_;
    QTemporaryDir temp_dir_;
};

// ---------------------------------------------------------------------------
// 纯解析面（零网络）
// ---------------------------------------------------------------------------

TEST(AccountClientParseTest, ErrorEnvelopeUnwrapped)
{
    QJsonObject body;
    QJsonObject err;
    err["code"] = "invalid_code";
    err["message"] = "wrong code";
    body["error"] = err;
    EXPECT_EQ(AccountClient::error_code_of(body, 400), "invalid_code");
    EXPECT_EQ(AccountClient::error_message_of(body), "wrong code");

    // 无 error 信封 → 回落 http_<status>
    EXPECT_EQ(AccountClient::error_code_of(QJsonObject(), 503), "http_503");
    // 错误体 message 兜底
    QJsonObject plain;
    plain["message"] = "plain";
    EXPECT_EQ(AccountClient::error_message_of(plain), "plain");
}

TEST(AccountClientParseTest, TokenFreshRespectsSkewAndUnknown)
{
    const qint64 now = 1'000'000;
    AccountIdentity id;
    id.access_expires_at_ms = now + 120 * 1000;
    EXPECT_TRUE(AccountClient::token_fresh(id, now));
    // 60s skew 窗内视为过期
    id.access_expires_at_ms = now + 30 * 1000;
    EXPECT_FALSE(AccountClient::token_fresh(id, now));
    id.access_expires_at_ms = now - 1000;
    EXPECT_FALSE(AccountClient::token_fresh(id, now));
    // 未知期限不拦截
    id.access_expires_at_ms = 0;
    EXPECT_TRUE(AccountClient::token_fresh(id, now));
}

// ---------------------------------------------------------------------------
// 注册 / 登录
// ---------------------------------------------------------------------------

TEST_F(AccountClientTest, VerifyCodeExchangesTokensAndPersistsIdentity)
{
    server_.set_next_result(verify_ok());
    AccountIdentity got;
    bool failed = false;
    QObject::connect(client_.get(), &AccountClient::signed_in, client_.get(),
            [&got](const AccountIdentity& i) { got = i; });
    QObject::connect(client_.get(), &AccountClient::account_failed, client_.get(),
            [&failed](const QString&, const QString&) { failed = true; });

    client_->verify_code("a@b.com", "123456", "register");
    ASSERT_TRUE(spin_until([&] { return !got.falcon_id.isEmpty() || failed; }));

    EXPECT_FALSE(failed);
    EXPECT_EQ(got.falcon_id, "usr_1");
    EXPECT_EQ(got.email, "a@b.com");
    EXPECT_TRUE(got.email_verified);
    EXPECT_EQ(client_->access_token(), "at_1");
    EXPECT_TRUE(client_->is_signed_in());

    // 落盘：store 文件含令牌与身份
    QFile f(client_->store_path());
    ASSERT_TRUE(f.exists());
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QJsonObject stored =
        QJsonDocument::fromJson(f.readAll()).object();
    EXPECT_EQ(stored["access_token"].toString(), "at_1");
    EXPECT_EQ(stored["refresh_token"].toString(), "rt_1");
    EXPECT_EQ(stored["falcon_id"].toString(), "usr_1");
}

TEST_F(AccountClientTest, RequestCodePostsEmailAndPurpose)
{
    server_.set_next_result(json_result(200, QJsonObject{{"ok", true}}));
    bool sent = false;
    QObject::connect(client_.get(), &AccountClient::code_sent, client_.get(),
            [&] { sent = true; });

    client_->request_code("a@b.com", "login");
    ASSERT_TRUE(spin_until([&] { return sent; }));

    const auto reqs = server_.requests();
    ASSERT_EQ(reqs.size(), 1);
    EXPECT_EQ(reqs[0].method, "POST");
    EXPECT_EQ(reqs[0].path, "/api/v1/auth/code");
    const QJsonObject body = QJsonDocument::fromJson(reqs[0].body).object();
    EXPECT_EQ(body["email"].toString(), "a@b.com");
    EXPECT_EQ(body["purpose"].toString(), "login");
}

TEST_F(AccountClientTest, VerifyCodeBodyCarriesEmailCodePurpose)
{
    server_.set_next_result(verify_ok());
    AccountIdentity got;
    QObject::connect(client_.get(), &AccountClient::signed_in, client_.get(),
            [&got](const AccountIdentity& i) { got = i; });
    client_->verify_code("a@b.com", "654321", "register");
    ASSERT_TRUE(spin_until([&] { return !got.falcon_id.isEmpty(); }));

    const QJsonObject body =
        QJsonDocument::fromJson(server_.requests().first().body).object();
    EXPECT_EQ(body["email"].toString(), "a@b.com");
    EXPECT_EQ(body["code"].toString(), "654321");
    EXPECT_EQ(body["purpose"].toString(), "register");
}

TEST_F(AccountClientTest, ServerErrorCodePropagated)
{
    server_.set_next_result(error_result(400, "invalid_code", "wrong code"));
    QString code, msg;
    bool other = false;
    QObject::connect(client_.get(), &AccountClient::account_failed, client_.get(),
            [&](const QString& c, const QString& m) {
                code = c;
                msg = m;
                other = true;
            });
    client_->request_code("a@b.com", "login");
    ASSERT_TRUE(spin_until([&] { return other; }));
    EXPECT_EQ(code, "invalid_code");
    EXPECT_EQ(msg, "wrong code");
    EXPECT_FALSE(client_->is_signed_in());
}

// ---------------------------------------------------------------------------
// 鉴权面
// ---------------------------------------------------------------------------

TEST_F(AccountClientTest, AuthenticatedRequestsCarryBearerAccessToken)
{
    // 先登录拿令牌
    server_.set_next_result(verify_ok());
    AccountIdentity id;
    QObject::connect(client_.get(), &AccountClient::signed_in, client_.get(),
            [&id](const AccountIdentity& i) { id = i; });
    client_->verify_code("a@b.com", "123456", "register");
    ASSERT_TRUE(spin_until([&] { return !id.falcon_id.isEmpty(); }));

    server_.set_next_result(json_result(200, user_object()));
    client_->fetch_profile();
    QJsonObject got;
    bool loaded = false;
    QObject::connect(client_.get(), &AccountClient::profile_loaded, client_.get(),
            [&](const AccountIdentity& i) {
                got = QJsonObject{
                    {"falcon_id", i.falcon_id},
                    {"email", i.email},
                };
                loaded = true;
            });
    ASSERT_TRUE(spin_until([&] { return loaded; }));

    const auto reqs = server_.requests();
    ASSERT_EQ(reqs.size(), 2);
    EXPECT_EQ(reqs[1].authorization, "Bearer at_1")
        << "Bearer 必须是 access_token，不是 falcon_id";
    EXPECT_EQ(reqs[1].method, "GET");
    EXPECT_EQ(reqs[1].path, "/api/v1/profile");
}

TEST_F(AccountClientTest, UnauthorizedClearsSessionAndSignsOut)
{
    server_.set_next_result(verify_ok());
    AccountIdentity id;
    QObject::connect(client_.get(), &AccountClient::signed_in, client_.get(),
            [&id](const AccountIdentity& i) { id = i; });
    client_->verify_code("a@b.com", "123456", "register");
    ASSERT_TRUE(spin_until([&] { return !id.falcon_id.isEmpty(); }));
    ASSERT_TRUE(QFile::exists(client_->store_path()));

    server_.set_next_result(error_result(401, "unauthorized", "revoked"));
    bool out = false;
    QObject::connect(client_.get(), &AccountClient::signed_out, client_.get(), [&] { out = true; });
    client_->fetch_profile();
    ASSERT_TRUE(spin_until([&] { return out; }));

    EXPECT_FALSE(client_->is_signed_in());
    EXPECT_TRUE(client_->access_token().isEmpty());
    EXPECT_FALSE(QFile::exists(client_->store_path()));
}

// ---------------------------------------------------------------------------
// refresh 旋转
// ---------------------------------------------------------------------------

TEST_F(AccountClientTest, RefreshRotatesRefreshTokenAndPersists)
{
    // 登录 → 首次令牌（计数 lambda 先于首次登录连接，故计到 1）
    server_.set_next_result(verify_ok("at_1", "rt_1"));
    int sign_in_count = 0;
    AccountIdentity refreshed;
    QObject::connect(client_.get(), &AccountClient::signed_in, client_.get(),
            [&](const AccountIdentity& i) {
                ++sign_in_count;
                refreshed = i;
            });
    client_->verify_code("a@b.com", "123456", "register");
    ASSERT_TRUE(spin_until([&] { return sign_in_count == 1; }));
    ASSERT_EQ(refreshed.email.toStdString(), "a@b.com");

    // refresh：服务端返回旋转后的新 refresh
    QJsonObject robj;
    robj["access_token"] = "at_2";
    robj["refresh_token"] = "rt_2";
    robj["expires_in"] = 3600;
    server_.set_next_result(json_result(200, robj));

    client_->refresh_session();
    ASSERT_TRUE(spin_until([&] { return sign_in_count == 2; }));
    EXPECT_EQ(client_->access_token(), "at_2");

    // 新 refresh 已落盘
    QFile f(client_->store_path());
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QJsonObject stored =
        QJsonDocument::fromJson(f.readAll()).object();
    EXPECT_EQ(stored["refresh_token"].toString(), "rt_2");
    EXPECT_EQ(stored["access_token"].toString(), "at_2");
}

TEST_F(AccountClientTest, RefreshWithoutTokenFailsLocally)
{
    QString code;
    bool failed = false;
    QObject::connect(client_.get(), &AccountClient::account_failed, client_.get(),
            [&](const QString& c, const QString&) {
                code = c;
                failed = true;
            });
    client_->refresh_session();
    EXPECT_TRUE(failed);
    EXPECT_EQ(code, "no_refresh_token");
    EXPECT_TRUE(server_.requests().isEmpty());
}

// ---------------------------------------------------------------------------
// 会话
// ---------------------------------------------------------------------------

TEST_F(AccountClientTest, SessionsLoadedParsed)
{
    QJsonObject s1;
    s1["id"] = "ses_1";
    s1["created_at"] = 100;
    s1["last_seen_at"] = 200;
    s1["current"] = true;
    QJsonObject d1;
    d1["id"] = "dev_1";
    d1["name"] = "laptop";
    s1["device"] = d1;
    QJsonObject s2;
    s2["id"] = "ses_2";
    s2["created_at"] = 300;
    QJsonObject body;
    body["sessions"] = QJsonArray{s1, s2};
    server_.set_next_result(json_result(200, body));

    QList<falcon::desktop::AccountSession> got;
    bool loaded = false;
    QObject::connect(client_.get(), &AccountClient::sessions_loaded, client_.get(),
            [&](const QList<falcon::desktop::AccountSession>& s) {
                got = s;
                loaded = true;
            });
    client_->fetch_sessions();
    ASSERT_TRUE(spin_until([&] { return loaded; }));
    ASSERT_EQ(got.size(), 2);
    EXPECT_EQ(got[0].id, "ses_1");
    EXPECT_TRUE(got[0].current);
    EXPECT_EQ(got[0].device_id, "dev_1");
    EXPECT_EQ(got[0].device_name, "laptop");
    EXPECT_EQ(got[0].created_at_ms, 100);
    EXPECT_EQ(got[0].last_seen_at_ms, 200);
    EXPECT_EQ(got[1].id, "ses_2");
}

TEST_F(AccountClientTest, RevokeSessionRefetchesList)
{
    server_.set_next_result(json_result(204, QJsonObject()));
    QJsonObject body;
    body["sessions"] = QJsonArray{};
    server_.set_next_result(json_result(200, body));

    int loads = 0;
    bool loaded = false;
    QObject::connect(client_.get(), &AccountClient::sessions_loaded, client_.get(),
            [&](const QList<falcon::desktop::AccountSession>&) {
                ++loads;
                loaded = true;
            });
    client_->revoke_session("ses_9");
    ASSERT_TRUE(spin_until([&] { return loaded; }));
    EXPECT_EQ(loads, 1);

    const auto reqs = server_.requests();
    ASSERT_EQ(reqs.size(), 2);
    EXPECT_EQ(reqs[0].method, "DELETE");
    EXPECT_EQ(reqs[0].path, "/api/v1/sessions/ses_9");
    EXPECT_EQ(reqs[1].method, "GET");
    EXPECT_EQ(reqs[1].path, "/api/v1/sessions");
}

// ---------------------------------------------------------------------------
// profile GET/PUT 同路径不同动词（Action 枚举回归钉子）
// ---------------------------------------------------------------------------

TEST_F(AccountClientTest, ProfileGetAndNicknamePutRouteSeparately)
{
    // 登录一次以拿到身份（PUT 需要 Bearer）
    server_.set_next_result(verify_ok());
    AccountIdentity id;
    QObject::connect(client_.get(), &AccountClient::signed_in, client_.get(),
            [&id](const AccountIdentity& i) { id = i; });
    client_->verify_code("a@b.com", "123456", "register");
    ASSERT_TRUE(spin_until([&] { return !id.falcon_id.isEmpty(); }));

    // GET /profile
    QJsonObject profile;
    profile["falcon_id"] = "usr_1";
    profile["nickname"] = "Old";
    profile["email_verified"] = true;
    server_.set_next_result(json_result(200, profile));
    AccountIdentity got;
    bool loaded = false;
    QObject::connect(client_.get(), &AccountClient::profile_loaded, client_.get(),
            [&](const AccountIdentity& i) { got = i; loaded = true; });
    client_->fetch_profile();
    ASSERT_TRUE(spin_until([&] { return loaded; }));
    EXPECT_EQ(got.nickname, "Old");

    // PUT /profile（同路径不同动词，动作不串）
    QJsonObject updated;
    updated["falcon_id"] = "usr_1";
    updated["nickname"] = "New";
    server_.set_next_result(json_result(200, updated));
    loaded = false;
    client_->set_nickname("New");
    ASSERT_TRUE(spin_until([&] { return loaded; }));
    EXPECT_EQ(got.nickname, "New");

    const auto reqs = server_.requests();
    ASSERT_EQ(reqs.size(), 3);
    EXPECT_EQ(reqs[1].method, "GET");
    EXPECT_EQ(reqs[1].path, "/api/v1/profile");
    EXPECT_EQ(reqs[2].method, "PUT");
    EXPECT_EQ(reqs[2].path, "/api/v1/profile");
    const QJsonObject put_body =
        QJsonDocument::fromJson(reqs[2].body).object();
    EXPECT_EQ(put_body["nickname"].toString(), "New");
}

// ---------------------------------------------------------------------------
// 设备
// ---------------------------------------------------------------------------

TEST_F(AccountClientTest, DevicesLoadedParsesBoundAndPending)
{
    QJsonObject bound;
    bound["id"] = "dev_1";
    bound["name"] = "desktop";
    bound["fingerprint"] = "aa:bb";
    bound["state"] = "confirmed";
    bound["confirmed_at"] = 500;
    QJsonObject pending;
    pending["id"] = "pnd_1";
    pending["display_code"] = "7Q2X";
    pending["name"] = "phone";
    pending["requested_at"] = 600;
    QJsonObject body;
    body["devices"] = QJsonArray{bound};
    body["pending"] = QJsonArray{pending};
    server_.set_next_result(json_result(200, body));

    QList<falcon::desktop::BoundDevice> b;
    QList<falcon::desktop::PendingDevice> p;
    bool loaded = false;
    QObject::connect(client_.get(), &AccountClient::devices_loaded, client_.get(),
            [&](const QList<falcon::desktop::BoundDevice>& bb,
                               const QList<falcon::desktop::PendingDevice>& pp) {
                b = bb;
                p = pp;
                loaded = true;
            });
    client_->fetch_devices();
    ASSERT_TRUE(spin_until([&] { return loaded; }));
    ASSERT_EQ(b.size(), 1);
    EXPECT_EQ(b[0].id, "dev_1");
    EXPECT_EQ(b[0].fingerprint, "aa:bb");
    EXPECT_EQ(b[0].confirmed_at_ms, 500);
    ASSERT_EQ(p.size(), 1);
    EXPECT_EQ(p[0].display_code, "7Q2X");
    EXPECT_EQ(p[0].requested_at_ms, 600);
}

TEST_F(AccountClientTest, ConfirmAndRevokeDeviceRefetchList)
{
    QJsonObject empty;
    empty["devices"] = QJsonArray{};
    empty["pending"] = QJsonArray{};

    // 第一次确认 → 然后重拉
    server_.set_next_result(json_result(204, QJsonObject()));
    server_.set_next_result(json_result(200, empty));

    int loads = 0;
    QObject::connect(client_.get(), &AccountClient::devices_loaded, client_.get(),
            [&](const QList<falcon::desktop::BoundDevice>&,
               const QList<falcon::desktop::PendingDevice>&) { ++loads; });
    client_->confirm_device("dev_1");
    ASSERT_TRUE(spin_until([&] { return loads == 1; }));

    server_.set_next_result(json_result(204, QJsonObject()));
    server_.set_next_result(json_result(200, empty));
    loads = 0;
    client_->revoke_device("dev_1");
    ASSERT_TRUE(spin_until([&] { return loads == 1; }));

    const auto reqs = server_.requests();
    ASSERT_EQ(reqs.size(), 4);
    EXPECT_EQ(reqs[0].method, "POST");
    EXPECT_EQ(reqs[0].path, "/api/v1/devices/dev_1/confirm");
    EXPECT_EQ(reqs[1].method, "GET");
    EXPECT_EQ(reqs[1].path, "/api/v1/devices");
    EXPECT_EQ(reqs[2].method, "DELETE");
    EXPECT_EQ(reqs[2].path, "/api/v1/devices/dev_1");
    EXPECT_EQ(reqs[3].method, "GET");
}

// ---------------------------------------------------------------------------
// 换邮箱
// ---------------------------------------------------------------------------

TEST_F(AccountClientTest, EmailChangeTwoStep)
{
    // 登录
    server_.set_next_result(verify_ok());
    AccountIdentity id;
    QObject::connect(client_.get(), &AccountClient::signed_in, client_.get(),
            [&id](const AccountIdentity& i) { id = i; });
    client_->verify_code("a@b.com", "123456", "register");
    ASSERT_TRUE(spin_until([&] { return !id.falcon_id.isEmpty(); }));

    // 第一段：request
    server_.set_next_result(json_result(200, QJsonObject{{"ok", true}}));
    bool requested = false;
    QObject::connect(client_.get(), &AccountClient::email_change_requested, client_.get(),
            [&] { requested = true; });
    client_->request_email_change("new@b.com");
    ASSERT_TRUE(spin_until([&] { return requested; }));

    const QJsonObject req_body =
        QJsonDocument::fromJson(server_.requests().last().body).object();
    EXPECT_EQ(req_body["new_email"].toString(), "new@b.com");

    // 第二段：confirm（携带双码）
    QJsonObject changed;
    changed["falcon_id"] = "usr_1";
    changed["email"] = "new@b.com";
    changed["nickname"] = "Falcon";
    changed["email_verified"] = false;
    server_.set_next_result(json_result(200, changed));
    AccountIdentity got;
    bool changed_ok = false;
    QObject::connect(client_.get(), &AccountClient::email_changed, client_.get(),
            [&](const AccountIdentity& i) { got = i; changed_ok = true; });
    client_->confirm_email_change("111111", "222222");
    ASSERT_TRUE(spin_until([&] { return changed_ok; }));
    EXPECT_EQ(got.email, "new@b.com");
    EXPECT_FALSE(got.email_verified);

    const QJsonObject conf_body =
        QJsonDocument::fromJson(server_.requests().last().body).object();
    EXPECT_EQ(conf_body["old_code"].toString(), "111111");
    EXPECT_EQ(conf_body["new_code"].toString(), "222222");
}

// ---------------------------------------------------------------------------
// 头像
// ---------------------------------------------------------------------------

TEST_F(AccountClientTest, UploadAvatarSendsBytesAndContentType)
{
    // 登录
    server_.set_next_result(verify_ok());
    AccountIdentity id;
    QObject::connect(client_.get(), &AccountClient::signed_in, client_.get(),
            [&id](const AccountIdentity& i) { id = i; });
    client_->verify_code("a@b.com", "123456", "register");
    ASSERT_TRUE(spin_until([&] { return !id.falcon_id.isEmpty(); }));

    // 造一个小 png
    const QString png_path = QDir(temp_dir_.path()).filePath("avatar.png");
    QFile png(png_path);
    ASSERT_TRUE(png.open(QIODevice::WriteOnly));
    png.write(QByteArray("\x89PNG\r\n\x1a\n fakepixels"));
    png.close();

    QJsonObject resp;
    resp["avatar_url"] = "https://cdn.example/avatar/usr_1.png";
    server_.set_next_result(json_result(200, resp));
    bool loaded = false;
    QObject::connect(client_.get(), &AccountClient::profile_loaded, client_.get(),
            [&](const AccountIdentity&) { loaded = true; });
    client_->upload_avatar(png_path);
    ASSERT_TRUE(spin_until([&] { return loaded; }));

    const auto reqs = server_.requests();
    ASSERT_EQ(reqs.size(), 2);
    EXPECT_EQ(reqs[1].method, "PUT");
    EXPECT_EQ(reqs[1].path, "/api/v1/profile/avatar");
    EXPECT_TRUE(reqs[1].content_type.startsWith("image/png"));
    EXPECT_EQ(reqs[1].body, QByteArray("\x89PNG\r\n\x1a\n fakepixels"));
}

TEST_F(AccountClientTest, AvatarOversizeRejectedLocally)
{
    const QString big_path = QDir(temp_dir_.path()).filePath("big.png");
    QFile f(big_path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(QByteArray(256 * 1024 + 1, 'x'));
    f.close();

    QString code;
    bool failed = false;
    QObject::connect(client_.get(), &AccountClient::account_failed, client_.get(),
            [&](const QString& c, const QString&) {
                code = c;
                failed = true;
            });
    client_->upload_avatar(big_path);
    EXPECT_TRUE(failed);
    EXPECT_EQ(code, "invalid_request");
    EXPECT_TRUE(server_.requests().isEmpty());
}

TEST_F(AccountClientTest, AvatarFetchWritesBytesToDisk)
{
    const QByteArray png_bytes("\x89PNG\r\n\x1a\n content");
    ScriptResult r;
    r.status = 200;
    r.content_type = "image/png";
    r.body = png_bytes;
    server_.set_next_result(r);

    const QString out_path = QDir(temp_dir_.path()).filePath("fetched.png");
    QString saved;
    bool got = false;
    QObject::connect(client_.get(), &AccountClient::avatar_saved, client_.get(),
            [&](const QString& p) { saved = p; got = true; });
    client_->fetch_avatar(out_path);
    ASSERT_TRUE(spin_until([&] { return got; }));
    EXPECT_EQ(saved, out_path);

    QFile f(out_path);
    ASSERT_TRUE(f.exists());
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(f.readAll(), png_bytes);
}

// ---------------------------------------------------------------------------
// 登出与本地凭据恢复
// ---------------------------------------------------------------------------

TEST_F(AccountClientTest, LogoutClearsLocalAndEmitsSignedOut)
{
    server_.set_next_result(verify_ok());
    AccountIdentity id;
    QObject::connect(client_.get(), &AccountClient::signed_in, client_.get(),
            [&id](const AccountIdentity& i) { id = i; });
    client_->verify_code("a@b.com", "123456", "register");
    ASSERT_TRUE(spin_until([&] { return !id.falcon_id.isEmpty(); }));

    server_.set_next_result(json_result(204, QJsonObject()));
    bool out = false;
    QObject::connect(client_.get(), &AccountClient::signed_out, client_.get(), [&] { out = true; });
    client_->logout();
    ASSERT_TRUE(spin_until([&] { return out; }));
    EXPECT_FALSE(client_->is_signed_in());
    EXPECT_FALSE(QFile::exists(client_->store_path()));

    const auto reqs = server_.requests();
    EXPECT_EQ(reqs.last().method, "POST");
    EXPECT_EQ(reqs.last().path, "/api/v1/auth/logout");
}

TEST_F(AccountClientTest, RestoreLocalSessionRoundTrip)
{
    // 第一个 client 登录并落盘
    {
        server_.set_next_result(verify_ok());
        AccountIdentity id;
        QObject::connect(client_.get(), &AccountClient::signed_in, client_.get(),
                [&id](const AccountIdentity& i) { id = i; });
        client_->verify_code("a@b.com", "123456", "register");
        ASSERT_TRUE(spin_until([&] { return !id.falcon_id.isEmpty(); }));
    }

    // 新 client 指向同一 store 恢复
    AccountClient restored(&nam_);
    restored.set_server_url(server_.url());
    restored.set_store_path(client_->store_path());
    EXPECT_TRUE(restored.restore_local_session());
    EXPECT_TRUE(restored.is_signed_in());
    EXPECT_EQ(restored.access_token(), "at_1");
    EXPECT_EQ(restored.identity().email, "a@b.com");
    EXPECT_EQ(restored.identity().falcon_id, "usr_1");
}

TEST_F(AccountClientTest, SignOutLocalClearsWithoutNetwork)
{
    server_.set_next_result(verify_ok());
    AccountIdentity id;
    QObject::connect(client_.get(), &AccountClient::signed_in, client_.get(),
            [&id](const AccountIdentity& i) { id = i; });
    client_->verify_code("a@b.com", "123456", "register");
    ASSERT_TRUE(spin_until([&] { return !id.falcon_id.isEmpty(); }));

    bool out = false;
    QObject::connect(client_.get(), &AccountClient::signed_out, client_.get(), [&] { out = true; });
    client_->sign_out_local();
    EXPECT_TRUE(out);
    EXPECT_FALSE(QFile::exists(client_->store_path()));
    EXPECT_TRUE(server_.requests().size() == 1);  // 仅登录请求，sign_out_local 不发网络
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
