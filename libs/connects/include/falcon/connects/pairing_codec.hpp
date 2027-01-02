/**
 * @file pairing_codec.hpp
 * @brief PairingInvitation / PairingResponse wire codec (DLC-107b)
 *
 * Little-endian, fixed-layout, no optional fields. Frame type byte first:
 * 0x01 = PairingInvitation, 0x02 = PairingResponse. Hex frames carry these
 * over falcon.pairExchange between daemons and their peers.
 */

#pragma once

#include <falcon/connects/pairing.hpp>

#include <array>
#include <cstdint>
#include <vector>

namespace falcon::connects {

inline constexpr std::uint8_t kPairingFrameInvitation = 0x01;
inline constexpr std::uint8_t kPairingFrameResponse = 0x02;

namespace detail {

inline void put_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) out.push_back((value >> (i * 8)) & 0xff);
}
inline void put_i64(std::vector<std::uint8_t>& out, std::int64_t value) {
    for (int i = 0; i < 8; ++i) out.push_back((value >> (i * 8)) & 0xff);
}
template <std::size_t N>
void put_bytes(std::vector<std::uint8_t>& out, const std::array<std::uint8_t, N>& bytes) {
    out.insert(out.end(), bytes.begin(), bytes.end());
}
inline bool take_u32(const std::vector<std::uint8_t>& in, std::size_t& at,
                     std::uint32_t& value) {
    if (at + 4 > in.size()) return false;
    value = in[at] | (in[at + 1] << 8) | (in[at + 2] << 16) | (in[at + 3] << 24);
    at += 4;
    return true;
}
inline bool take_i64(const std::vector<std::uint8_t>& in, std::size_t& at,
                     std::int64_t& value) {
    if (at + 8 > in.size()) return false;
    std::uint64_t raw = 0;
    for (int i = 0; i < 8; ++i) raw |= static_cast<std::uint64_t>(in[at + i]) << (i * 8);
    value = static_cast<std::int64_t>(raw);
    at += 8;
    return true;
}
template <std::size_t N>
bool take_bytes(const std::vector<std::uint8_t>& in, std::size_t& at,
                std::array<std::uint8_t, N>& out) {
    if (at + N > in.size()) return false;
    std::copy(in.begin() + at, in.begin() + at + N, out.begin());
    at += N;
    return true;
}

} // namespace detail

inline std::vector<std::uint8_t> encode_pairing_invitation(
    const PairingInvitation& invitation) {
    std::vector<std::uint8_t> out;
    out.push_back(kPairingFrameInvitation);
    detail::put_u32(out, invitation.version);
    detail::put_bytes(out, invitation.nonce);
    detail::put_bytes(out, invitation.initiator_public_key);
    detail::put_i64(out, invitation.expires_at_ms);
    detail::put_bytes(out, invitation.signature);
    detail::put_bytes(out, invitation.proof);
    return out;
}  // GCOVR_EXCL_LINE

inline bool decode_pairing_invitation(const std::vector<std::uint8_t>& frame,
                                      PairingInvitation& out) {
    std::size_t at = 0;
    if (frame.empty() || frame[0] != kPairingFrameInvitation) return false;
    at = 1;
    return detail::take_u32(frame, at, out.version)
        && detail::take_bytes(frame, at, out.nonce)
        && detail::take_bytes(frame, at, out.initiator_public_key)
        && detail::take_i64(frame, at, out.expires_at_ms)
        && detail::take_bytes(frame, at, out.signature)
        && detail::take_bytes(frame, at, out.proof)
        && at == frame.size();
}

inline std::vector<std::uint8_t> encode_pairing_response(
    const PairingResponse& response) {
    std::vector<std::uint8_t> out;
    out.push_back(kPairingFrameResponse);
    detail::put_u32(out, response.version);
    detail::put_bytes(out, response.nonce);
    detail::put_bytes(out, response.initiator_public_key);
    detail::put_bytes(out, response.responder_public_key);
    detail::put_i64(out, response.expires_at_ms);
    detail::put_bytes(out, response.signature);
    detail::put_bytes(out, response.proof);
    return out;
}  // GCOVR_EXCL_LINE

inline bool decode_pairing_response(const std::vector<std::uint8_t>& frame,
                                    PairingResponse& out) {
    std::size_t at = 0;
    if (frame.empty() || frame[0] != kPairingFrameResponse) return false;
    at = 1;
    return detail::take_u32(frame, at, out.version)
        && detail::take_bytes(frame, at, out.nonce)
        && detail::take_bytes(frame, at, out.initiator_public_key)
        && detail::take_bytes(frame, at, out.responder_public_key)
        && detail::take_i64(frame, at, out.expires_at_ms)
        && detail::take_bytes(frame, at, out.signature)
        && detail::take_bytes(frame, at, out.proof)
        && at == frame.size();
}

} // namespace falcon::connects
