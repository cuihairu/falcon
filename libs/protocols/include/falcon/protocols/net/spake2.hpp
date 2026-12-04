/**
 * @file spake2.hpp
 * @brief SPAKE2 password-authenticated key exchange (RFC 9382)
 * @author Falcon Team
 * @date 2026-12-04
 *
 * Ciphersuite: SPAKE2-P256-SHA256-HKDF-HMAC (RFC 9382 Table 1). P-256
 * arithmetic via OpenSSL EC/BN primitives (no EVP-level equivalent for
 * custom point operations; EC_GROUP/EC_POINT are not deprecated in 3.x),
 * hashing/KDF/MAC via EVP primitives. The password (one-time pairing code)
 * is stretched with scrypt (N=2^14, r=8, p=1) into the protocol scalars
 * before any frame exists.
 *
 * 协议步（RFC 9382 §3；DDC-004）：发起方 A 发 pA = x·G + w·M，应答方 B 回
 * pB = y·G + w·N；双方各自算 K = h·x·(pB − w·N) / h·y·(pA − w·M)（P-256
 * 余因子 h=1），K 塌到无穷远点即中止（§3.2——知道 w 的一方可以构造
 * pB = w·N 塌 K，必须拒绝而不是用已知点派生密钥）。共享密钥与确认密钥
 * 从 §3.3 转录 TT 派生；确认 = HMAC-SHA256。
 *
 * 本文件只组装 RFC 协议步，全部 4 条 Appendix B 测试向量在 spake2_test
 * 钉死；编解码与角色语义之上的编排（帧/状态机/一次性码/身份交换）在
 * pairing_protocol.hpp。
 */

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace falcon::net {

/// SEC1 uncompressed P-256 point encoding (pA / pB on the wire)
inline constexpr std::size_t kSpake2ShareBytes = 65;
/// Ke / Ka / KcA / KcB length (RFC 9382 §4; half of SHA-256 output)
inline constexpr std::size_t kSpake2SecretBytes = 16;
/// Key confirmation tag length (HMAC-SHA256)
inline constexpr std::size_t kSpake2ConfirmBytes = 32;
/// SHA-256 transcript digest length
inline constexpr std::size_t kSpake2HashBytes = 32;

/// Protocol step failures (ordered by where they surface)
enum class Spake2Error {
    kOk = 0,
    /// peer share is not a valid P-256 point (or is the identity element)
    kInvalidPoint,
    /// process called before the local share was generated
    kMissingLocalShare,
    /// protocol already completed or misused
    kStateError,
    /// shared point collapsed to identity (RFC 9382 §3.2 abort)
    kIdentitySharedSecret,
    /// peer confirmation tag mismatch — the two sides hold different keys
    /// (different code, tampered share, replayed share)
    kConfirmationFailed,
    /// OpenSSL primitive failure
    kCrypto,
};

/// Key material derived from a completed SPAKE2 exchange
struct Spake2Secrets {
    /// session key (RFC 9382 §4 Ke) — input to the pairing session key
    std::array<uint8_t, kSpake2SecretBytes> session_key{};
    /// confirmation MAC key (Ka)
    std::array<uint8_t, kSpake2SecretBytes> mac_key{};
    /// key used for OUR confirmation tag (KcA for initiator, KcB for responder)
    std::array<uint8_t, kSpake2SecretBytes> confirm_key_self{};
    /// key the PEER used for its confirmation tag
    std::array<uint8_t, kSpake2SecretBytes> confirm_key_peer{};
    /// SHA-256(TT); identity signatures bind this digest
    std::array<uint8_t, kSpake2HashBytes> transcript_hash{};
    /// raw transcript TT (RFC 9382 §3.3)
    std::vector<uint8_t> transcript;
};

/**
 * @brief Party A of RFC 9382 §3: generates and sends pA first, uses fixed
 *        point M. In the pairing flow this is the side that initiates.
 */
class Spake2Initiator {
public:
    Spake2Initiator();
    ~Spake2Initiator(); // pimpl: both defined in the .cpp where Impl is complete

    /**
     * @brief Prepare an exchange for @p password (normalized one-time code
     *        bytes). Derives w via scrypt and draws a random x. Returns
     *        false only on crypto failure.
     */
    bool init(const std::vector<uint8_t>& password);

    /**
     * @brief Test seam: explicit w / x (64-byte big-endian, reduced mod the
     *        group order) plus transcript identities for RFC 9382 Appendix B
     *        vectors and fast tests. Skips scrypt entirely.
     */
    bool init_with_scalars(const std::array<uint8_t, 64>& w,
                           const std::array<uint8_t, 64>& x,
                           const std::string& identity_a = {},
                           const std::string& identity_b = {});

    /// Generate and remember pA = x·G + w·M. False on crypto failure.
    bool generate_share(std::array<uint8_t, kSpake2ShareBytes>& out);

    /**
     * @brief Process pB and derive the key schedule plus our confirmation
     *        tag cA. @p secrets always filled on success.
     */
    Spake2Error process_peer_share(const std::vector<uint8_t>& peer_share,
                                   Spake2Secrets& secrets,
                                   std::array<uint8_t, kSpake2ConfirmBytes>& confirm_out);

    /// Verify the responder confirmation cB (kConfirmationFailed on mismatch).
    Spake2Error verify_peer_confirmation(const Spake2Secrets& secrets,
                                         const std::array<uint8_t, kSpake2ConfirmBytes>& tag);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Party B of RFC 9382 §3: answers with pB after receiving pA, uses
 *        fixed point N. In the pairing flow this is the accepting side.
 */
class Spake2Responder {
public:
    Spake2Responder();
    ~Spake2Responder(); // pimpl: both defined in the .cpp where Impl is complete

    /// See Spake2Initiator::init.
    bool init(const std::vector<uint8_t>& password);

    /// See Spake2Initiator::init_with_scalars (y instead of x).
    bool init_with_scalars(const std::array<uint8_t, 64>& w,
                           const std::array<uint8_t, 64>& y,
                           const std::string& identity_a = {},
                           const std::string& identity_b = {});

    /**
     * @brief Process pA, produce pB = y·G + w·N, the key schedule and our
     *        confirmation tag cB.
     */
    Spake2Error process_peer_share(const std::vector<uint8_t>& peer_share,
                                   std::array<uint8_t, kSpake2ShareBytes>& share_out,
                                   Spake2Secrets& secrets,
                                   std::array<uint8_t, kSpake2ConfirmBytes>& confirm_out);

    /// Verify the initiator confirmation cA.
    Spake2Error verify_peer_confirmation(const Spake2Secrets& secrets,
                                         const std::array<uint8_t, kSpake2ConfirmBytes>& tag);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/**
 * @brief Stretch a one-time code into the SPAKE2 scalar w.
 *
 * w = scrypt("falcon/pairing/v1/w1" || code, N=2^14, r=8, p=1, 64 bytes)
 *     reduced mod the P-256 group order (64 output bytes avoid mod bias,
 *     NIST SP 800-56Ar3 suggestion). Domain-separated from other falcon
 *     KDFs. Exposed for tests (determinism, cross-role equality).
 */
bool derive_spake2_w(const std::vector<uint8_t>& password, std::array<uint8_t, 64>& w_out);

} // namespace falcon::net
