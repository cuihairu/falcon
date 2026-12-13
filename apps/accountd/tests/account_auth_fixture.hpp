#pragma once

// ============================================================================
// falcon-accountd M1 认证面测试 fixture：
//
// TestClock       —— 可推进的时钟（限频窗口 / code TTL / token 过期全走它）
// FakeMailSender  —— 内存捕获验证码（生产 CurlMailSender 的测试替身，A5）
// AuthFixture     —— 每用例重装 ServiceContext（真链路走 drogon 路由 +
//                    ServiceContext 单例注入缝，与 main() 生产装配同一批
//                    控制器代码）：时钟归零递增（同时滑出限频窗口）、
//                    清空三表、重装 HS256 + sqlite3 假件上下文
//
// 验证码提取：FakeMailSender 捕获的正文里抓首个 6 位数段
// ============================================================================

#include "accountd_test_harness.hpp"

#include "clock.hpp"
#include "config.hpp"
#include "crypto_util.hpp"
#include "db.hpp"
#include "jwt.hpp"
#include "mail_sender.hpp"
#include "service_context.hpp"

#include <nlohmann/json.hpp>

#include <openssl/evp.h>

#include <cctype>
#include <mutex>
#include <regex>
#include <stdexcept>

namespace falcon::accountd::test {

using nlohmann::json;

/// 可推进时钟（ctx 持 shared_ptr<Clock>，测试持同一对象推进）
class TestClock final : public Clock
{
public:
    std::int64_t now_s() const override
    {
        std::lock_guard<std::mutex> lock(mu_);
        return now_s_;
    }
    void set_now(std::int64_t t)
    {
        std::lock_guard<std::mutex> lock(mu_);
        now_s_ = t;
    }
    void advance(std::int64_t s)
    {
        std::lock_guard<std::mutex> lock(mu_);
        now_s_ += s;
    }

private:
    mutable std::mutex mu_;
    std::int64_t now_s_ = 0;
};

/// 验证码捕获假件
class FakeMailSender final : public MailSender
{
public:
    void send(const MailMessage& msg) override
    {
        std::lock_guard<std::mutex> lock(mu_);
        sent_.push_back(msg);
    }

    std::vector<MailMessage> sent() const
    {
        std::lock_guard<std::mutex> lock(mu_);
        return sent_;
    }

    void clear()
    {
        std::lock_guard<std::mutex> lock(mu_);
        sent_.clear();
    }

    /// 该邮箱最近一封邮件正文里的 6 位验证码（无 → 空串断言失败用）
    std::string last_code_for(const std::string& email) const
    {
        std::lock_guard<std::mutex> lock(mu_);
        const std::regex six_digits("[0-9]{6}");
        for (auto it = sent_.rbegin(); it != sent_.rend(); ++it) {
            if (it->to != email) continue;
            std::smatch m;
            if (std::regex_search(it->body, m, six_digits)) {
                return m.str();
            }
        }
        return {};
    }

private:
    mutable std::mutex mu_;
    std::vector<MailMessage> sent_;
};

/// Ed25519 测试设备身份（模拟设备端：私钥只在本对象，服务端只收公钥；
/// 签名口径 = Ed25519 签 sha256(nonce)，§3.3）
class TestDeviceKey
{
public:
    TestDeviceKey()
    {
        EVP_PKEY_CTX* kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
        EVP_PKEY* pkey = nullptr;
        if (!kctx || EVP_PKEY_keygen_init(kctx) != 1 ||
            EVP_PKEY_keygen(kctx, &pkey) != 1) {
            // 测试基建失败：抛出让用例红成基建错误而不是断言假绿
            if (kctx) EVP_PKEY_CTX_free(kctx);
            throw std::runtime_error("Ed25519 test keygen failed");
        }
        EVP_PKEY_CTX_free(kctx);
        pkey_ = pkey;
        unsigned char raw[32];
        size_t len = sizeof(raw);
        if (EVP_PKEY_get_raw_public_key(pkey_, raw, &len) != 1 ||
            len != 32) {
            EVP_PKEY_free(pkey_);
            throw std::runtime_error("Ed25519 raw pubkey failed");
        }
        pub32_.assign(reinterpret_cast<char*>(raw), len);
    }

    ~TestDeviceKey() { EVP_PKEY_free(pkey_); }
    TestDeviceKey(const TestDeviceKey&) = delete;
    TestDeviceKey& operator=(const TestDeviceKey&) = delete;

    const std::string& pub32() const { return pub32_; }
    std::string pub_b64url() const { return base64url_encode(pub32_); }

    /// 对任意消息的 Ed25519 单段签名（attest 传 sha256(nonce)）
    std::string sign(const std::string& msg) const
    {
        EVP_MD_CTX* ctx = EVP_MD_CTX_new();
        size_t siglen = 64;
        std::string sig(siglen, '\0');
        const bool ok =
            ctx && EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, pkey_) == 1 &&
            EVP_DigestSign(ctx, reinterpret_cast<unsigned char*>(sig.data()),
                           &siglen,
                           reinterpret_cast<const unsigned char*>(msg.data()),
                           msg.size()) == 1;
        if (ctx) EVP_MD_CTX_free(ctx);
        if (!ok) {
            throw std::runtime_error("Ed25519 sign failed");
        }
        sig.resize(siglen);
        return sig;
    }

private:
    EVP_PKEY* pkey_ = nullptr;
    std::string pub32_;
};

/// 每用例重装 ServiceContext 的 fixture（drogon 控制器每请求经
/// service_context() 取用——重装即刻生效，无需重启 app）
class AuthFixture : public ::testing::Test
{
protected:
    void SetUp() override
    {
        // 时钟按用例递增：滑出全部限频窗口（60s / 1h），用例间零串扰
        clock_ = std::make_shared<TestClock>();
        clock_->set_now(1'700'000'000 + 7'200 * (++base_seq()));
        mail_ = std::make_shared<FakeMailSender>();
        install(/*registration_open=*/true);
        clean_tables();
    }

    /// 服务间 lookup 令牌（ACC-SRV-006）：fixture 安装时配置，测试用此令牌
    static std::string lookup_token() { return "svc-lookup-token-for-tests"; }

    static std::shared_ptr<TestClock> clock() { return current_clock_; }
    static std::shared_ptr<FakeMailSender> mail() { return current_mail_; }

    /// 用例专属邮箱（同用例内多次请求共享 24h 窗口，跨用例隔离）
    static std::string email(const std::string& tag)
    {
        return "u" + std::to_string(++base_seq()) + tag + "@test.example";
    }

    static HttpResponse post_code(uint16_t port, const std::string& email,
                                  const std::string& purpose)
    {
        const json body = {{"email", email}, {"purpose", purpose}};
        return http_request(port, "POST", "/api/v1/auth/code", body.dump());
    }

    static HttpResponse post_verify(uint16_t port, const std::string& email,
                                    const std::string& code,
                                    const std::string& purpose)
    {
        const json body = {{"email", email}, {"code", code},
                           {"purpose", purpose}};
        return http_request(port, "POST", "/api/v1/auth/verify-code",
                            body.dump());
    }

    /// 请求码 + 从假件抽码 + 验证，返回 200 应答体（仅限正常放行路径）
    static json register_or_login(uint16_t port, const std::string& email,
                                  const std::string& purpose)
    {
        const HttpResponse code_resp = post_code(port, email, purpose);
        EXPECT_EQ(code_resp.status, 202) << "code request failed";
        const std::string code = mail()->last_code_for(email);
        EXPECT_EQ(code.size(), 6U) << "no code captured for " << email;
        const HttpResponse resp =
            post_verify(port, email, code, purpose);
        EXPECT_EQ(resp.status, 200) << "verify failed: " << resp.body;
        return json::parse(resp.body);
    }

    /// 关注册面用例：users 表直插一行（绕过 API 造已知账号）
    static void seed_user(drogon::orm::DbClient& db, const std::string& email,
                          const std::string& falcon_id, std::int64_t now)
    {
        db.execSqlSync(
            "INSERT INTO users (falcon_id, email, email_verified, nickname,"
            " created_at, updated_at) VALUES ($1, $2, 1, '', $3, $3)",
            falcon_id, email, now);
    }

    /// 重装上下文（注册面开关/资料上限测试用；0 = 保留默认）
    void install(bool registration_open, std::int64_t avatar_max_bytes = 0,
                 int nickname_max = 0)
    {
        if (!db_) {
            db_ = open_db(db_path());
            migrate_db(*db_);
        }
        AccountdConfig cfg;
        cfg.registration_open = registration_open;
        if (avatar_max_bytes > 0) cfg.avatar_max_bytes = avatar_max_bytes;
        if (nickname_max > 0) cfg.nickname_max = nickname_max;
        cfg.device_lookup_token = lookup_token();
        cfg.jwt_rs256 = false;
        cfg.jwt_hs256_secret = "accountd-test-secret-0123456789abcdef";
        auto jwt = JwtIssuer::make_hs256(cfg.jwt_hs256_secret);
        auto ctx = make_service_context(std::move(cfg), db_, clock_, mail_,
                                        std::move(jwt));
        set_service_context(std::move(ctx));
        current_clock_ = clock_;
        current_mail_ = mail_;
    }

    static void clean_tables()
    {
        if (!db_) return;
        // 子表先清（sqlite 未开外键约束，但清序照依赖方向，防遗留行串扰）
        db_->execSqlSync("DELETE FROM group_key_wraps");
        db_->execSqlSync("DELETE FROM group_key_rotation_leases");
        db_->execSqlSync("DELETE FROM group_keys");
        db_->execSqlSync("DELETE FROM group_permissions");
        db_->execSqlSync("DELETE FROM group_members");
        db_->execSqlSync("DELETE FROM share_groups");
        db_->execSqlSync("DELETE FROM friendships");
        db_->execSqlSync("DELETE FROM devices");
        db_->execSqlSync("DELETE FROM email_changes");
        db_->execSqlSync("DELETE FROM sessions");
        db_->execSqlSync("DELETE FROM email_verifications");
        db_->execSqlSync("DELETE FROM users");
    }

    static std::string& db_path()
    {
        static std::string path = [] {
            // Tests run against an in-memory DB: no file, nothing to clean up,
            // and every test binary starts from the same clean schema. The
            // server path (ACC-SRV-007) still exercises real on-disk
            // persistence; only the throwaway test dialect is memory-backed.
            // "filename=" is open_db()'s connInfo framing, not a directory.
            return std::string("filename=:memory:");
        }();
        return path;
    }

    static std::int64_t& base_seq()
    {
        static std::int64_t n = 0;
        return n;
    }

    std::shared_ptr<TestClock> clock_;
    std::shared_ptr<FakeMailSender> mail_;
    static inline std::shared_ptr<drogon::orm::DbClient> db_;
    static inline std::shared_ptr<TestClock> current_clock_;
    static inline std::shared_ptr<FakeMailSender> current_mail_;
};

} // namespace falcon::accountd::test
