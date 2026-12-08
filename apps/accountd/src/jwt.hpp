/**
 * @file jwt.hpp
 * @brief JWT 自实现（A4）：OpenSSL EVP 双算法 HS256 / RS256，算法
 *        白名单硬编码 {HS256, RS256}——alg 头不在白名单（含 alg=none）
 *        或与签发方算法不符一律拒。claims：sub / fid / sid / iat /
 *        exp / jti
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <openssl/evp.h>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>

namespace falcon::accountd {

struct JwtClaims
{
    std::int64_t user_id = 0;       // sub
    std::string falcon_id;          // fid
    std::int64_t session_id = 0;    // sid
    std::int64_t issued_at = 0;     // iat
    std::int64_t expires_at = 0;    // exp
    std::string jti;
};

/// 验证失败（区分过期与其它坏 token——错误码映射 token_expired /
/// unauthorized）
class JwtVerifyError : public std::runtime_error
{
public:
    explicit JwtVerifyError(bool expired)
        : std::runtime_error(expired ? "token_expired" : "unauthorized"),
          expired(expired)
    {
    }
    bool expired;
};

class JwtIssuer
{
public:
    enum class Alg { HS256, RS256 };

    explicit JwtIssuer(Alg alg, std::string hs_secret,
                       std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>
                           private_key,
                       std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>
                           public_key);
    ~JwtIssuer();

    JwtIssuer(const JwtIssuer&) = delete;
    JwtIssuer& operator=(const JwtIssuer&) = delete;

    Alg alg() const { return alg_; }

    /// HS256 issuer（对称密钥；单实例自托管形态）
    static std::unique_ptr<JwtIssuer> make_hs256(const std::string& secret);

    /// RS256 issuer（私钥签发 / 公钥验证；PEM 文件路径，§5 配置面）
    static std::unique_ptr<JwtIssuer> make_rs256_from_pem(
        const std::string& private_key_path, const std::string& public_key_path);

    /// 生成 RSA 密钥对 PEM（部署工具/测试用；返回 {私钥 PEM, 公钥 PEM}）
    static std::pair<std::string, std::string> generate_rsa_pem(int bits);

    /// 签发 access token（15 min 寿命由调用方写入 exp）
    std::string issue(const JwtClaims& claims) const;

    /// 验证：白名单 + 签名 + exp（now_s 由调用方注入——测试可推进
    /// 时钟过期 token）；失败抛 JwtVerifyError
    JwtClaims verify(const std::string& token, std::int64_t now_s) const;

private:
    Alg alg_;
    std::string hs_secret_;
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> private_key_;
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> public_key_;
};

/// base64url（RFC 4648 无填充）编码/解码；解码失败抛 std::runtime_error
std::string base64url_encode(const std::string& raw);
std::string base64url_decode(const std::string& text);

} // namespace falcon::accountd
