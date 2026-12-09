/**
 * @file jwt.cpp
 * @brief JWT issue/verify implementation (OpenSSL EVP; nlohmann for header and claims)
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "jwt.hpp"

#include <nlohmann/json.hpp>

#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>

#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace falcon::accountd {

namespace {

using nlohmann::json;

const char* const k_b64url =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

std::string sign_hmac_sha256(const std::string& key, const std::string& data)
{
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> pkey(
        EVP_PKEY_new_mac_key(EVP_PKEY_HMAC, nullptr,
                             reinterpret_cast<const unsigned char*>(key.data()),
                             static_cast<int>(key.size())),
        EVP_PKEY_free);
    if (!pkey) {
        throw std::runtime_error("HMAC key setup failed");
    }
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) {
        throw std::runtime_error("MD ctx alloc failed");
    }
    std::string sig;
    size_t sig_len = 0;
    bool ok = EVP_DigestSignInit(ctx, nullptr, EVP_sha256(), nullptr,
                                 pkey.get()) == 1 &&
              EVP_DigestSign(ctx, nullptr, &sig_len,
                             reinterpret_cast<const unsigned char*>(data.data()),
                             data.size()) == 1;
    if (ok) {
        sig.resize(sig_len);
        ok = EVP_DigestSign(
                 ctx, reinterpret_cast<unsigned char*>(sig.data()), &sig_len,
                 reinterpret_cast<const unsigned char*>(data.data()),
                 data.size()) == 1;
    }
    EVP_MD_CTX_free(ctx);
    if (!ok) {
        throw std::runtime_error("HMAC sign failed");
    }
    sig.resize(sig_len);
    return sig;
}

std::string sign_rsa_sha256(EVP_PKEY* pkey, const std::string& data)
{
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) {
        throw std::runtime_error("MD ctx alloc failed");
    }
    std::string sig;
    size_t sig_len = 0;
    bool ok = EVP_DigestSignInit(ctx, nullptr, EVP_sha256(), nullptr, pkey) ==
                  1 &&
              EVP_DigestSign(ctx, nullptr, &sig_len,
                             reinterpret_cast<const unsigned char*>(data.data()),
                             data.size()) == 1;
    if (ok) {
        sig.resize(sig_len);
        ok = EVP_DigestSign(
                 ctx, reinterpret_cast<unsigned char*>(sig.data()), &sig_len,
                 reinterpret_cast<const unsigned char*>(data.data()),
                 data.size()) == 1;
    }
    EVP_MD_CTX_free(ctx);
    if (!ok) {
        throw std::runtime_error("RSA sign failed");
    }
    sig.resize(sig_len);
    return sig;
}

/// RSA-SHA256 (RS256) verification; returns false on signature mismatch (never throws)
bool verify_rsa_sha256(EVP_PKEY* pkey, const std::string& data,
                       const std::string& sig)
{
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) {
        return false;
    }
    const bool ok = EVP_DigestVerifyInit(ctx, nullptr, EVP_sha256(), nullptr,
                                         pkey) == 1 &&
                    EVP_DigestVerify(
                        ctx,
                        reinterpret_cast<const unsigned char*>(sig.data()),
                        sig.size(),
                        reinterpret_cast<const unsigned char*>(data.data()),
                        data.size()) == 1;
    EVP_MD_CTX_free(ctx);
    return ok;
}

/// Constant-time comparison (the JWT signature check contract)
bool ct_equal(const std::string& a, const std::string& b)
{
    if (a.size() != b.size()) {
        return false;
    }
    const unsigned char* pa = reinterpret_cast<const unsigned char*>(a.data());
    const unsigned char* pb = reinterpret_cast<const unsigned char*>(b.data());
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(pa[i] ^ pb[i]);
    }
    return diff == 0;
}

std::string read_file(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open " + path);
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

} // namespace

std::string base64url_encode(const std::string& raw)
{
    std::string out;
    out.reserve((raw.size() * 4 + 2) / 3);
    int bits = 0;
    unsigned int acc = 0;
    for (unsigned char c : raw) {
        acc = (acc << 8) | c;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            out.push_back(k_b64url[(acc >> bits) & 0x3F]);
        }
    }
    if (bits > 0) {
        out.push_back(k_b64url[(acc << (6 - bits)) & 0x3F]);
    }
    return out;
}

std::string base64url_decode(const std::string& text)
{
    std::string out;
    int bits = 0;
    unsigned int acc = 0;
    for (char ch : text) {
        const char* pos = std::strchr(k_b64url, ch);
        // base64url relies on '=' padding: this implementation does not emit it, so a pad char means a bad token
        if (!pos || ch == '\0') {
            throw std::runtime_error("bad base64url");
        }
        acc = (acc << 6) | static_cast<unsigned int>(pos - k_b64url);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xFF));
        }
    }
    return out;
}

JwtIssuer::JwtIssuer(Alg alg, std::string hs_secret,
                     std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>
                         private_key,
                     std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>
                         public_key)
    : alg_(alg),
      hs_secret_(std::move(hs_secret)),
      private_key_(std::move(private_key)),
      public_key_(std::move(public_key))
{
}

JwtIssuer::~JwtIssuer() = default;

std::unique_ptr<JwtIssuer> JwtIssuer::make_hs256(const std::string& secret)
{
    if (secret.size() < 32) {
        throw std::runtime_error("HS256 secret too short (need >= 32 bytes)");
    }
    return std::unique_ptr<JwtIssuer>(new JwtIssuer(
        Alg::HS256, secret,
        {nullptr, EVP_PKEY_free}, {nullptr, EVP_PKEY_free}));
}

std::unique_ptr<JwtIssuer> JwtIssuer::make_rs256_from_pem(
    const std::string& private_key_path, const std::string& public_key_path)
{
    // read_file returns a temporary: BIO_new_mem_buf does not copy, so the
    // buffer must outlive the PEM_read_bio_* calls, not just the expression.
    const std::string priv_pem = read_file(private_key_path);
    const std::string pub_pem = read_file(public_key_path);
    BIO* priv_bio = BIO_new_mem_buf(priv_pem.data(),
                                    static_cast<int>(priv_pem.size()));
    BIO* pub_bio = BIO_new_mem_buf(pub_pem.data(),
                                   static_cast<int>(pub_pem.size()));
    if (!priv_bio || !pub_bio) {
        BIO_free(priv_bio);
        BIO_free(pub_bio);
        throw std::runtime_error("BIO alloc failed");
    }
    EVP_PKEY* priv = PEM_read_bio_PrivateKey(priv_bio, nullptr, nullptr,
                                             nullptr);
    EVP_PKEY* pub = PEM_read_bio_PUBKEY(pub_bio, nullptr, nullptr, nullptr);
    BIO_free(priv_bio);
    BIO_free(pub_bio);
    if (!priv || !pub) {
        EVP_PKEY_free(priv);
        EVP_PKEY_free(pub);
        throw std::runtime_error("invalid JWT key PEM");
    }
    return std::unique_ptr<JwtIssuer>(new JwtIssuer(
        Alg::RS256, {},
        {priv, EVP_PKEY_free}, {pub, EVP_PKEY_free}));
}

std::pair<std::string, std::string> JwtIssuer::generate_rsa_pem(int bits)
{
    EVP_PKEY* pkey = EVP_RSA_gen(static_cast<unsigned int>(bits));
    if (!pkey) {
        throw std::runtime_error("RSA keygen failed");
    }
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> holder(pkey,
                                                               EVP_PKEY_free);
    BIO* priv_bio = BIO_new(BIO_s_mem());
    BIO* pub_bio = BIO_new(BIO_s_mem());
    if (!priv_bio || !pub_bio ||
        PEM_write_bio_PrivateKey(priv_bio, pkey, nullptr, nullptr, 0, nullptr,
                                 nullptr) != 1 ||
        PEM_write_bio_PUBKEY(pub_bio, pkey) != 1) {
        BIO_free(priv_bio);
        BIO_free(pub_bio);
        throw std::runtime_error("PEM export failed");
    }
    char* priv_data = nullptr;
    char* pub_data = nullptr;
    const long priv_len = BIO_get_mem_data(priv_bio, &priv_data);
    const long pub_len = BIO_get_mem_data(pub_bio, &pub_data);
    std::pair<std::string, std::string> out{std::string(priv_data, static_cast<size_t>(priv_len)),
                                            std::string(pub_data, static_cast<size_t>(pub_len))};
    BIO_free(priv_bio);
    BIO_free(pub_bio);
    return out;
}

std::string JwtIssuer::issue(const JwtClaims& claims) const
{
    const char* alg_name = (alg_ == Alg::RS256) ? "RS256" : "HS256";
    json header = {{"alg", alg_name}, {"typ", "JWT"}};
    json payload = {{"sub", claims.user_id},
                    {"fid", claims.falcon_id},
                    {"sid", claims.session_id},
                    {"iat", claims.issued_at},
                    {"exp", claims.expires_at},
                    {"jti", claims.jti}};
    const std::string head_b64 =
        base64url_encode(header.dump()) + "." + base64url_encode(payload.dump());
    std::string sig;
    if (alg_ == Alg::RS256) {
        sig = sign_rsa_sha256(private_key_.get(), head_b64);
    } else {
        sig = sign_hmac_sha256(hs_secret_, head_b64);
    }
    return head_b64 + "." + base64url_encode(sig);
}

JwtClaims JwtIssuer::verify(const std::string& token,
                            std::int64_t now_s) const
{
    // Split into three segments; any other count is a bad token (fail fast, no timing-sensitive surface)
    const auto p1 = token.find('.');
    if (p1 == std::string::npos) {
        throw JwtVerifyError(false);
    }
    const auto p2 = token.find('.', p1 + 1);
    if (p2 == std::string::npos || token.find('.', p2 + 1) != std::string::npos) {
        throw JwtVerifyError(false);
    }
    const std::string head_b64 = token.substr(0, p1);
    const std::string payload_b64 = token.substr(p1 + 1, p2 - p1 - 1);
    const std::string sig_b64 = token.substr(p2 + 1);

    json header;
    try {
        header = json::parse(base64url_decode(head_b64));
    } catch (const std::exception&) {
        throw JwtVerifyError(false);
    }
    if (!header.is_object() || !header.contains("alg") ||
        !header["alg"].is_string()) {
        throw JwtVerifyError(false);
    }
    // Algorithm allowlist (A4): none / any other algorithm / mismatch with the issuer is rejected
    const std::string alg_name = header["alg"].get<std::string>();
    const bool expect_rs = (alg_ == Alg::RS256);
    if (alg_name != (expect_rs ? "RS256" : "HS256")) {
        throw JwtVerifyError(false);
    }

    const std::string signed_data = head_b64 + "." + payload_b64;
    std::string sig;
    try {
        sig = base64url_decode(sig_b64);
    } catch (const std::exception&) {
        throw JwtVerifyError(false);
    }

    bool sig_ok = false;
    if (expect_rs) {
        sig_ok = verify_rsa_sha256(public_key_.get(), signed_data, sig);
    } else {
        const std::string expect = sign_hmac_sha256(hs_secret_, signed_data);
        sig_ok = ct_equal(expect, sig);
    }
    if (!sig_ok) {
        throw JwtVerifyError(false);
    }

    json payload;
    try {
        payload = json::parse(base64url_decode(payload_b64));
    } catch (const std::exception&) {
        throw JwtVerifyError(false);
    }
    if (!payload.is_object()) {
        throw JwtVerifyError(false);
    }

    JwtClaims claims;
    try {
        claims.user_id = payload.at("sub").get<std::int64_t>();
        claims.falcon_id = payload.at("fid").get<std::string>();
        claims.session_id = payload.at("sid").get<std::int64_t>();
        claims.issued_at = payload.at("iat").get<std::int64_t>();
        claims.expires_at = payload.at("exp").get<std::int64_t>();
        claims.jti = payload.at("jti").get<std::string>();
    } catch (const std::exception&) {
        throw JwtVerifyError(false);
    }

    const std::int64_t now = now_s;
    if (claims.expires_at <= now) {
        throw JwtVerifyError(true);
    }
    return claims;
}

} // namespace falcon::accountd
