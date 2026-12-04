/**
 * @file spake2.cpp
 * @brief SPAKE2 (RFC 9382) implementation over OpenSSL P-256 primitives
 * @author Falcon Team
 * @date 2026-12-04
 */

#include "falcon/protocols/net/spake2.hpp"

#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>

#include <algorithm>
#include <cstring>

namespace falcon::net {
namespace {

/// P-256 group order n (SEC 2 / RFC 9382)
const char kGroupOrderHex[] =
    "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551";
/// RFC 9382 §6 fixed point M for P-256 (compressed SEC1)
const char kPointMHex[] =
    "02886e2f97ace46e55ba9dd7242579f2993b64e16ef3dcab95afd497333d8fa12f";
/// RFC 9382 §6 fixed point N for P-256 (compressed SEC1)
const char kPointNHex[] =
    "03d8bbd6c639c62937b04d997f38c3770719c629d7014d49a24b4f98baa1292b49";

/// scrypt parameters for code stretching (RFC 9382 recommends an MHF; these
/// are the reference choice: 16 MiB of memory, ~100 ms)
constexpr uint64_t kScryptN = 1ULL << 14;
constexpr uint32_t kScryptR = 8;
constexpr uint32_t kScryptP = 1;
/// scrypt working-memory allowance (128·N·r = 16 MiB; headroom for buffers)
constexpr uint64_t kScryptMaxMem = 64ULL << 20;

/// Confirmation-key HKDF info label (RFC 9382 §2.2; AAD empty in falcon)
const char kConfirmationKeysInfo[] = "ConfirmationKeys";

/// RFC 9382 §3.3 transcript element: 8-byte little-endian length prefix
void append_length_prefixed(std::vector<uint8_t>& tt, const uint8_t* data, std::size_t len)
{
    for (int i = 0; i < 8; ++i) {
        tt.push_back(static_cast<uint8_t>((len >> (8 * i)) & 0xff));
    }
    tt.insert(tt.end(), data, data + len);
}

bool hex_to_bytes(const char* hex, std::vector<uint8_t>& out)
{
    const std::size_t len = std::strlen(hex);
    if (len % 2 != 0) {
        return false;
    }
    out.reserve(len / 2);
    for (std::size_t i = 0; i < len; i += 2) {
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        const int hi = nibble(hex[i]);
        const int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return true;
}

/// SHA-256 one-shot; false on OpenSSL failure
bool sha256(const uint8_t* data, std::size_t len, std::array<uint8_t, 32>& out)
{
    unsigned int out_len = 0;
    return EVP_Digest(data, len, out.data(), &out_len, EVP_sha256(), nullptr) > 0
        && out_len == out.size();
}

bool hmac_sha256(const uint8_t* key, std::size_t key_len,
                 const uint8_t* data, std::size_t data_len,
                 std::array<uint8_t, kSpake2ConfirmBytes>& out)
{
    unsigned int out_len = 0;
    return HMAC(EVP_sha256(), key, static_cast<int>(key_len), data, data_len,
                out.data(), &out_len) != nullptr
        && out_len == out.size();
}

/// HKDF (RFC 5869) extract-then-expand with an all-zero salt of HashLen
/// bytes: PRK = HMAC-SHA256(0^32, @p ikm), then Expand with @p info. This
/// is what the RFC 9382 confirmation-key step means by HKDF(...) with the
/// salt implied (the Appendix B vectors pin the extract; a bare Expand on
/// the same input yields different KcA/KcB).
bool hkdf_zero_salt_extract_expand(const uint8_t* ikm, std::size_t ikm_len,
                                   const std::string& info,
                                   uint8_t* out, std::size_t out_len)
{
    const std::array<uint8_t, 32> zero_salt{};
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_HKDF, nullptr);
    if (!ctx) {
        return false;
    }
    bool ok = EVP_PKEY_derive_init(ctx) > 0
        && EVP_PKEY_CTX_hkdf_mode(ctx, EVP_PKEY_HKDEF_MODE_EXTRACT_AND_EXPAND) > 0
        && EVP_PKEY_CTX_set_hkdf_md(ctx, EVP_sha256()) > 0
        && EVP_PKEY_CTX_set1_hkdf_salt(ctx, zero_salt.data(),
               static_cast<int>(zero_salt.size())) > 0
        && EVP_PKEY_CTX_set1_hkdf_key(ctx, ikm, static_cast<int>(ikm_len)) > 0
        && EVP_PKEY_CTX_add1_hkdf_info(ctx,
               reinterpret_cast<const uint8_t*>(info.data()),
               static_cast<int>(info.size())) > 0
        && EVP_PKEY_derive(ctx, out, &out_len) > 0;
    EVP_PKEY_CTX_free(ctx);
    return ok;
}

/// Scoped EC group (P-256) so every helper shares one construction path
struct GroupGuard {
    EC_GROUP* group = nullptr;
    GroupGuard() : group(EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1)) {}
    ~GroupGuard() { EC_GROUP_free(group); }
    explicit operator bool() const { return group != nullptr; }
};

/// Shared per-exchange state: the group, fixed points, order
struct GroupCtx {
    EC_GROUP* group = nullptr;
    EC_POINT* m_point = nullptr;
    EC_POINT* n_point = nullptr;
    BIGNUM* order = nullptr;
    BN_CTX* bn_ctx = nullptr;

    GroupCtx()
    {
        group = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
        if (!group) {
            return;
        }
        m_point = EC_POINT_new(group);
        n_point = EC_POINT_new(group);
        order = BN_new();
        bn_ctx = BN_CTX_new();
        std::vector<uint8_t> m_bytes;
        std::vector<uint8_t> n_bytes;
        if (!m_point || !n_point || !order || !bn_ctx
            || !hex_to_bytes(kPointMHex, m_bytes) || !hex_to_bytes(kPointNHex, n_bytes)
            || EC_POINT_oct2point(group, m_point, m_bytes.data(), m_bytes.size(), bn_ctx) != 1
            || EC_POINT_oct2point(group, n_point, n_bytes.data(), n_bytes.size(), bn_ctx) != 1
            || BN_hex2bn(&order, kGroupOrderHex) == 0) {
            release();
        }
    }
    ~GroupCtx() { release(); }

    void release()
    {
        if (bn_ctx) BN_CTX_free(bn_ctx);
        if (order) BN_free(order);
        if (m_point) EC_POINT_free(m_point);
        if (n_point) EC_POINT_free(n_point);
        if (group) EC_GROUP_free(group);
        bn_ctx = nullptr;
        order = nullptr;
        m_point = nullptr;
        n_point = nullptr;
        group = nullptr;
    }

    explicit operator bool() const { return group != nullptr && order != nullptr; }
};

/// SEC1 uncompressed encode; false on failure (out left untouched)
bool encode_point(EC_GROUP* group, BN_CTX* bn_ctx, const EC_POINT* point,
                  std::array<uint8_t, kSpake2ShareBytes>& out)
{
    std::size_t len = EC_POINT_point2oct(group, point, POINT_CONVERSION_UNCOMPRESSED,
                                         out.data(), out.size(), bn_ctx);
    return len == out.size();
}

/// Decode a peer share. Identity element / off-curve / wrong length are all
/// kInvalidPoint (P-256 cofactor 1: on-curve implies the prime-order group).
Spake2Error decode_point(EC_GROUP* group, BN_CTX* bn_ctx,
                         const std::vector<uint8_t>& bytes, EC_POINT** out)
{
    if (bytes.size() != kSpake2ShareBytes) {
        return Spake2Error::kInvalidPoint;
    }
    if (EC_POINT_oct2point(group, *out, bytes.data(), bytes.size(), bn_ctx) != 1) {
        return Spake2Error::kInvalidPoint;
    }
    if (EC_POINT_is_at_infinity(group, *out) == 1) {
        return Spake2Error::kInvalidPoint;
    }
    return Spake2Error::kOk;
}

/// Wide (64-byte big-endian) reduction mod the group order
bool wide_reduce(EC_GROUP* group, BN_CTX* bn_ctx, const BIGNUM* order,
                 const std::array<uint8_t, 64>& wide, BIGNUM** out)
{
    (void)group;
    BIGNUM* value = BN_bin2bn(wide.data(), static_cast<int>(wide.size()), nullptr);
    if (!value) {
        return false;
    }
    bool ok = BN_mod(*out, value, order, bn_ctx) == 1;
    BN_free(value);
    return ok;
}

/// RFC 9382 §3.3 transcript TT (lengths 8-byte little-endian; w big-endian
/// padded to 32 bytes — matches the RFC 9382 Appendix B vectors)
void build_transcript(const std::string& identity_a, const std::string& identity_b,
                      const uint8_t* p_a, std::size_t p_a_len,
                      const uint8_t* p_b, std::size_t p_b_len,
                      const std::array<uint8_t, kSpake2ShareBytes>& k_bytes,
                      const std::array<uint8_t, 32>& w_be,
                      std::vector<uint8_t>& tt_out)
{
    tt_out.clear();
    append_length_prefixed(tt_out, reinterpret_cast<const uint8_t*>(identity_a.data()),
                           identity_a.size());
    append_length_prefixed(tt_out, reinterpret_cast<const uint8_t*>(identity_b.data()),
                           identity_b.size());
    append_length_prefixed(tt_out, p_a, p_a_len);
    append_length_prefixed(tt_out, p_b, p_b_len);
    append_length_prefixed(tt_out, k_bytes.data(), k_bytes.size());
    append_length_prefixed(tt_out, w_be.data(), w_be.size());
}

/// Key schedule from the shared point: TT → SHA-256 → Ke/Ka, HKDF → KcA/KcB.
/// confirm_key_self/confirm_key_peer are ROLE-RELATIVE (initiator signs with
/// KcA, responder with KcB — RFC 9382 §2.8), so @p initiator picks the split.
bool compute_secrets(EC_GROUP* group, BN_CTX* bn_ctx, const EC_POINT* k_point,
                     const std::string& identity_a, const std::string& identity_b,
                     const uint8_t* p_a, std::size_t p_a_len,
                     const uint8_t* p_b, std::size_t p_b_len,
                     const BIGNUM* w, bool initiator,
                     Spake2Secrets& secrets)
{
    std::array<uint8_t, kSpake2ShareBytes> k_bytes{};
    if (!encode_point(group, bn_ctx, k_point, k_bytes)) {
        return false;
    }
    // w big-endian, zero padded to 32 bytes (already reduced mod order)
    std::array<uint8_t, 32> w_be{};
    int w_len = BN_num_bytes(w);
    if (w_len < 0 || w_len > 32) {
        return false;
    }
    BN_bn2bin(w, w_be.data() + (32 - w_len));

    build_transcript(identity_a, identity_b, p_a, p_a_len, p_b, p_b_len,
                     k_bytes, w_be, secrets.transcript);
    std::array<uint8_t, 32> digest{};
    if (!sha256(secrets.transcript.data(), secrets.transcript.size(), digest)) {
        return false;
    }
    std::copy(digest.begin(), digest.begin() + kSpake2SecretBytes,
              secrets.session_key.begin());
    std::copy(digest.begin() + kSpake2SecretBytes, digest.end(), secrets.mac_key.begin());
    std::array<uint8_t, 2 * kSpake2SecretBytes> confirm_keys{};
    if (!hkdf_zero_salt_extract_expand(
            secrets.mac_key.data(), secrets.mac_key.size(),
            kConfirmationKeysInfo, confirm_keys.data(), confirm_keys.size())) {
        return false;
    }
    const auto self_half = initiator ? confirm_keys.begin()
                                     : confirm_keys.begin() + kSpake2SecretBytes;
    const auto peer_half = initiator ? confirm_keys.begin() + kSpake2SecretBytes
                                     : confirm_keys.begin();
    std::copy(self_half, self_half + kSpake2SecretBytes, secrets.confirm_key_self.begin());
    std::copy(peer_half, peer_half + kSpake2SecretBytes, secrets.confirm_key_peer.begin());
    secrets.transcript_hash = digest;
    return true;
}

/// Confirmation tag: HMAC-SHA256(KcX, TT)
bool confirmation_tag(const std::array<uint8_t, kSpake2SecretBytes>& key,
                      const std::vector<uint8_t>& transcript,
                      std::array<uint8_t, kSpake2ConfirmBytes>& out)
{
    return hmac_sha256(key.data(), key.size(), transcript.data(), transcript.size(), out);
}

/// Common password → w derivation (scrypt stretch + mod order)
bool derive_w(EC_GROUP* group, BN_CTX* bn_ctx, const BIGNUM* order,
              const std::vector<uint8_t>& password, BIGNUM** w_out)
{
    const std::string label = "falcon/pairing/v1/w1";
    std::vector<uint8_t> ikm(label.begin(), label.end());
    ikm.insert(ikm.end(), password.begin(), password.end());
    std::array<uint8_t, 64> wide{};
    if (EVP_PBE_scrypt(reinterpret_cast<const char*>(ikm.data()), ikm.size(),
                       nullptr, 0, kScryptN, kScryptR, kScryptP, kScryptMaxMem,
                       wide.data(), wide.size()) != 1) {
        return false;
    }
    return wide_reduce(group, bn_ctx, order, wide, w_out);
}

/// Random nonzero scalar in [1, order)
bool random_scalar(EC_GROUP* group, BN_CTX* bn_ctx, const BIGNUM* order, BIGNUM** out)
{
    (void)group;
    (void)bn_ctx;
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (BN_rand_range(*out, order) != 1) {
            return false;
        }
        if (!BN_is_zero(*out)) {
            return true;
        }
    }
    return false;
}

/// Shared exchange state for both roles
struct ExchangeBase {
    GroupCtx ctx;
    BIGNUM* w = nullptr;
    BIGNUM* role_scalar = nullptr; // x (initiator) or y (responder)
    std::string identity_a;
    std::string identity_b;

    explicit ExchangeBase(const std::string& a, const std::string& b)
        : identity_a(a), identity_b(b)
    {
        if (ctx) {
            w = BN_new();
            role_scalar = BN_new();
            if (!w || !role_scalar) {
                ctx.release();
            }
        }
    }
    virtual ~ExchangeBase()
    {
        if (w) BN_free(w);
        if (role_scalar) BN_free(role_scalar);
    }

    ExchangeBase(const ExchangeBase&) = delete;
    ExchangeBase& operator=(const ExchangeBase&) = delete;

    /// Transcript identities (RFC 9382 §3.3); set before any share is sent
    void set_identities(const std::string& a, const std::string& b)
    {
        identity_a = a;
        identity_b = b;
    }

    bool valid() const { return static_cast<bool>(ctx); }
    bool init_common(const std::vector<uint8_t>& password)
    {
        return derive_w(ctx.group, ctx.bn_ctx, ctx.order, password, &w);
    }
    bool init_with_w(const std::array<uint8_t, 64>& w_wide)
    {
        return wide_reduce(ctx.group, ctx.bn_ctx, ctx.order, w_wide, &w);
    }
};

} // namespace

struct Spake2Initiator::Impl : ExchangeBase {
    using ExchangeBase::ExchangeBase;
    std::array<uint8_t, kSpake2ShareBytes> p_a{};
    bool share_generated = false;
    bool finished = false;
};

struct Spake2Responder::Impl : ExchangeBase {
    using ExchangeBase::ExchangeBase;
    bool finished = false;
};

Spake2Initiator::Spake2Initiator() = default;
Spake2Initiator::~Spake2Initiator() = default;

bool Spake2Initiator::init(const std::vector<uint8_t>& password)
{
    impl_ = std::make_unique<Impl>("", "");
    if (!impl_->valid() || !impl_->init_common(password)
        || !random_scalar(impl_->ctx.group, impl_->ctx.bn_ctx, impl_->ctx.order,
                          &impl_->role_scalar)) {
        impl_.reset();
        return false;
    }
    return true;
}

bool Spake2Initiator::init_with_scalars(const std::array<uint8_t, 64>& w,
                                        const std::array<uint8_t, 64>& x,
                                        const std::string& identity_a,
                                        const std::string& identity_b)
{
    impl_ = std::make_unique<Impl>(identity_a, identity_b);
    if (!impl_->valid() || !impl_->init_with_w(w)) {
        impl_.reset();
        return false;
    }
    // x reduced mod order directly (vector scalars are already canonical,
    // but the reduction is harmless and keeps one code path)
    if (!wide_reduce(impl_->ctx.group, impl_->ctx.bn_ctx, impl_->ctx.order, x,
                     &impl_->role_scalar)) {
        impl_.reset();
        return false;
    }
    return true;
}

bool Spake2Initiator::generate_share(std::array<uint8_t, kSpake2ShareBytes>& out)
{
    if (!impl_ || !impl_->valid() || impl_->share_generated || impl_->finished) {
        return false;
    }
    EC_POINT* share = EC_POINT_new(impl_->ctx.group);
    if (!share) {
        return false;
    }
    // pA = x·G + w·M
    bool ok = EC_POINT_mul(impl_->ctx.group, share, impl_->role_scalar,
                           impl_->ctx.m_point, impl_->w, impl_->ctx.bn_ctx) == 1
        && encode_point(impl_->ctx.group, impl_->ctx.bn_ctx, share, impl_->p_a);
    EC_POINT_free(share);
    if (!ok) {
        return false;
    }
    impl_->share_generated = true;
    out = impl_->p_a;
    return true;
}

Spake2Error Spake2Initiator::process_peer_share(const std::vector<uint8_t>& peer_share,
                                                Spake2Secrets& secrets,
                                                std::array<uint8_t, kSpake2ConfirmBytes>& confirm_out)
{
    if (!impl_ || !impl_->valid()) {
        return Spake2Error::kCrypto;
    }
    if (!impl_->share_generated) {
        return Spake2Error::kMissingLocalShare;
    }
    if (impl_->finished) {
        return Spake2Error::kStateError;
    }
    EC_POINT* p_b = EC_POINT_new(impl_->ctx.group);
    EC_POINT* w_n = EC_POINT_new(impl_->ctx.group);
    EC_POINT* base = EC_POINT_new(impl_->ctx.group);
    EC_POINT* k_point = EC_POINT_new(impl_->ctx.group);
    if (!p_b || !w_n || !base || !k_point) {
        EC_POINT_free(p_b);
        EC_POINT_free(w_n);
        EC_POINT_free(base);
        EC_POINT_free(k_point);
        return Spake2Error::kCrypto;
    }
    Spake2Error err = Spake2Error::kOk;
    do {
        err = decode_point(impl_->ctx.group, impl_->ctx.bn_ctx, peer_share, &p_b);
        if (err != Spake2Error::kOk) {
            break;
        }
        // w·N, then base = pB − w·N
        if (EC_POINT_mul(impl_->ctx.group, w_n, nullptr, impl_->ctx.n_point,
                         impl_->w, impl_->ctx.bn_ctx) != 1) {
            err = Spake2Error::kCrypto;
            break;
        }
        EC_POINT_invert(impl_->ctx.group, w_n, impl_->ctx.bn_ctx);
        if (EC_POINT_add(impl_->ctx.group, base, p_b, w_n, impl_->ctx.bn_ctx) != 1) {
            err = Spake2Error::kCrypto;
            break;
        }
        // K = x·(pB − w·N)
        if (EC_POINT_mul(impl_->ctx.group, k_point, nullptr, base,
                         impl_->role_scalar, impl_->ctx.bn_ctx) != 1) {
            err = Spake2Error::kCrypto;
            break;
        }
        if (EC_POINT_is_at_infinity(impl_->ctx.group, k_point) == 1) {
            err = Spake2Error::kIdentitySharedSecret;
            break;
        }
        if (!compute_secrets(impl_->ctx.group, impl_->ctx.bn_ctx, k_point,
                             impl_->identity_a, impl_->identity_b,
                             impl_->p_a.data(), impl_->p_a.size(),
                             peer_share.data(), peer_share.size(),
                             impl_->w, /*initiator=*/true, secrets)) {
            err = Spake2Error::kCrypto;
            break;
        }
        if (!confirmation_tag(secrets.confirm_key_self, secrets.transcript, confirm_out)) {
            err = Spake2Error::kCrypto;
            break;
        }
        impl_->finished = true;
    } while (false);
    EC_POINT_free(p_b);
    EC_POINT_free(w_n);
    EC_POINT_free(base);
    EC_POINT_free(k_point);
    return err;
}

Spake2Error Spake2Initiator::verify_peer_confirmation(
    const Spake2Secrets& secrets, const std::array<uint8_t, kSpake2ConfirmBytes>& tag)
{
    std::array<uint8_t, kSpake2ConfirmBytes> expected{};
    if (!confirmation_tag(secrets.confirm_key_peer, secrets.transcript, expected)) {
        return Spake2Error::kCrypto;
    }
    if (CRYPTO_memcmp(expected.data(), tag.data(), tag.size()) != 0) {
        return Spake2Error::kConfirmationFailed;
    }
    return Spake2Error::kOk;
}

Spake2Responder::Spake2Responder() = default;
Spake2Responder::~Spake2Responder() = default;

bool Spake2Responder::init(const std::vector<uint8_t>& password)
{
    impl_ = std::make_unique<Impl>("", "");
    if (!impl_->valid() || !impl_->init_common(password)
        || !random_scalar(impl_->ctx.group, impl_->ctx.bn_ctx, impl_->ctx.order,
                          &impl_->role_scalar)) {
        impl_.reset();
        return false;
    }
    return true;
}

bool Spake2Responder::init_with_scalars(const std::array<uint8_t, 64>& w,
                                        const std::array<uint8_t, 64>& y,
                                        const std::string& identity_a,
                                        const std::string& identity_b)
{
    impl_ = std::make_unique<Impl>(identity_a, identity_b);
    if (!impl_->valid() || !impl_->init_with_w(w)) {
        impl_.reset();
        return false;
    }
    if (!wide_reduce(impl_->ctx.group, impl_->ctx.bn_ctx, impl_->ctx.order, y,
                     &impl_->role_scalar)) {
        impl_.reset();
        return false;
    }
    return true;
}

Spake2Error Spake2Responder::process_peer_share(const std::vector<uint8_t>& peer_share,
                                                std::array<uint8_t, kSpake2ShareBytes>& share_out,
                                                Spake2Secrets& secrets,
                                                std::array<uint8_t, kSpake2ConfirmBytes>& confirm_out)
{
    if (!impl_ || !impl_->valid()) {
        return Spake2Error::kCrypto;
    }
    if (impl_->finished) {
        return Spake2Error::kStateError;
    }
    EC_POINT* p_a = EC_POINT_new(impl_->ctx.group);
    EC_POINT* w_m = EC_POINT_new(impl_->ctx.group);
    EC_POINT* base = EC_POINT_new(impl_->ctx.group);
    EC_POINT* k_point = EC_POINT_new(impl_->ctx.group);
    EC_POINT* p_b = EC_POINT_new(impl_->ctx.group);
    if (!p_a || !w_m || !base || !k_point || !p_b) {
        EC_POINT_free(p_a);
        EC_POINT_free(w_m);
        EC_POINT_free(base);
        EC_POINT_free(k_point);
        EC_POINT_free(p_b);
        return Spake2Error::kCrypto;
    }
    Spake2Error err = Spake2Error::kOk;
    do {
        err = decode_point(impl_->ctx.group, impl_->ctx.bn_ctx, peer_share, &p_a);
        if (err != Spake2Error::kOk) {
            break;
        }
        // w·M, then base = pA − w·M
        if (EC_POINT_mul(impl_->ctx.group, w_m, nullptr, impl_->ctx.m_point,
                         impl_->w, impl_->ctx.bn_ctx) != 1) {
            err = Spake2Error::kCrypto;
            break;
        }
        EC_POINT_invert(impl_->ctx.group, w_m, impl_->ctx.bn_ctx);
        if (EC_POINT_add(impl_->ctx.group, base, p_a, w_m, impl_->ctx.bn_ctx) != 1) {
            err = Spake2Error::kCrypto;
            break;
        }
        // K = y·(pA − w·M)
        if (EC_POINT_mul(impl_->ctx.group, k_point, nullptr, base,
                         impl_->role_scalar, impl_->ctx.bn_ctx) != 1) {
            err = Spake2Error::kCrypto;
            break;
        }
        if (EC_POINT_is_at_infinity(impl_->ctx.group, k_point) == 1) {
            err = Spake2Error::kIdentitySharedSecret;
            break;
        }
        // pB = y·G + w·N
        if (EC_POINT_mul(impl_->ctx.group, p_b, impl_->role_scalar,
                         impl_->ctx.n_point, impl_->w, impl_->ctx.bn_ctx) != 1
            || !encode_point(impl_->ctx.group, impl_->ctx.bn_ctx, p_b, share_out)) {
            err = Spake2Error::kCrypto;
            break;
        }
        if (!compute_secrets(impl_->ctx.group, impl_->ctx.bn_ctx, k_point,
                             impl_->identity_a, impl_->identity_b,
                             peer_share.data(), peer_share.size(),
                             share_out.data(), share_out.size(),
                             impl_->w, /*initiator=*/false, secrets)) {
            err = Spake2Error::kCrypto;
            break;
        }
        if (!confirmation_tag(secrets.confirm_key_self, secrets.transcript, confirm_out)) {
            err = Spake2Error::kCrypto;
            break;
        }
        impl_->finished = true;
    } while (false);
    EC_POINT_free(p_a);
    EC_POINT_free(w_m);
    EC_POINT_free(base);
    EC_POINT_free(k_point);
    EC_POINT_free(p_b);
    return err;
}

Spake2Error Spake2Responder::verify_peer_confirmation(
    const Spake2Secrets& secrets, const std::array<uint8_t, kSpake2ConfirmBytes>& tag)
{
    std::array<uint8_t, kSpake2ConfirmBytes> expected{};
    if (!confirmation_tag(secrets.confirm_key_peer, secrets.transcript, expected)) {
        return Spake2Error::kCrypto;
    }
    if (CRYPTO_memcmp(expected.data(), tag.data(), tag.size()) != 0) {
        return Spake2Error::kConfirmationFailed;
    }
    return Spake2Error::kOk;
}

bool derive_spake2_w(const std::vector<uint8_t>& password, std::array<uint8_t, 64>& w_out)
{
    GroupGuard group;
    if (!group) {
        return false;
    }
    BN_CTX* bn_ctx = BN_CTX_new();
    if (!bn_ctx) {
        return false;
    }
    BIGNUM* order = BN_new();
    BIGNUM* w = BN_new();
    bool ok = false;
    if (order && w && BN_hex2bn(&order, kGroupOrderHex) != 0
        && derive_w(group.group, bn_ctx, order, password, &w)) {
        // zero-pad the reduced scalar to 64 bytes big-endian
        std::memset(w_out.data(), 0, w_out.size());
        int len = BN_num_bytes(w);
        if (len >= 0 && len <= 64) {
            BN_bn2bin(w, w_out.data() + (64 - len));
            ok = true;
        }
    }
    if (w) BN_free(w);
    if (order) BN_free(order);
    BN_CTX_free(bn_ctx);
    return ok;
}

} // namespace falcon::net
