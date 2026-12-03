// ============================================================================
// SwarmRelayProto 实现：帧编解码 + 控制帧 JSON 形状（DDC-003）
// ============================================================================

#include "swarm_relay_proto.hpp"

#include <nlohmann/json.hpp>

#include <cstring>

#include "swarm_crypto.hpp"
#include "swarm_protocol.hpp"

namespace falcon::swarm {

namespace {

// relay 专属线字段名（复用 kFieldNodeId/kFieldPubkey/kFieldNonce/kFieldSig）
constexpr char kFieldTo[] = "to";
constexpr char kFieldEphPub[] = "eph_pub";
constexpr char kFieldFrom[] = "from";
constexpr char kFieldFromPub[] = "from_pub";
constexpr char kFieldSid[] = "sid";
constexpr char kFieldReason[] = "reason";

void put_u32be(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v >> 24));
    out.push_back(static_cast<uint8_t>(v >> 16));
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}

void put_u16be(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}

uint32_t get_u32be(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint16_t get_u16be(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) |
                                 static_cast<uint16_t>(p[1]));
}

// 通用形状门：object + 必需 string 字段齐全（多余字段不拒——签名覆盖面
// 由 signing_params 的 canonical 重建保证，多余字段进不了签名）
bool has_string_fields(const nlohmann::json& j,
                       std::initializer_list<const char*> fields) {
    if (!j.is_object()) {
        return false;
    }
    for (const char* f : fields) {
        if (!j.contains(f) || !j.at(f).is_string()) {
            return false;
        }
    }
    return true;
}

}  // namespace

std::vector<uint8_t> encode_relay_frame(const RelayFrame& frame) {
    if (frame.sid.size() > kRelaySidMaxLen) {
        return {};
    }
    const uint32_t body_len = static_cast<uint32_t>(
        kRelayFrameBodyMin + frame.sid.size() + frame.payload.size());
    std::vector<uint8_t> out;
    out.reserve(4 + body_len);
    put_u32be(out, body_len);
    out.push_back(frame.type);
    put_u16be(out, static_cast<uint16_t>(frame.sid.size()));
    out.insert(out.end(), frame.sid.begin(), frame.sid.end());
    out.insert(out.end(), frame.payload.begin(), frame.payload.end());
    return out;
}

bool decode_relay_frame(const uint8_t* data, std::size_t len,
                        RelayFrame& out) {
    if (!data || len < kRelayFrameWireMin) {
        return false;
    }
    const uint32_t body_len = get_u32be(data);
    // 严格自洽：前缀必须恰好覆盖剩余字节（无尾随、无短缺）
    if (body_len != static_cast<uint32_t>(len - 4)) {
        return false;
    }
    const uint16_t sid_len = get_u16be(data + 5);
    if (sid_len > kRelaySidMaxLen ||
        static_cast<std::size_t>(sid_len) + kRelayFrameBodyMin > body_len) {
        return false;
    }
    out.type = data[4];
    out.sid.assign(reinterpret_cast<const char*>(data + 7), sid_len);
    const uint8_t* payload_begin = data + 7 + sid_len;
    const std::size_t payload_len = body_len - kRelayFrameBodyMin - sid_len;
    out.payload.assign(payload_begin, payload_begin + payload_len);
    return true;
}

std::string build_ident_payload(const RelayIdentPayload& p) {
    return canonical_json(nlohmann::json{
        {kFieldNodeId, p.node_id},
        {kFieldPubkey, p.pubkey},
        {kFieldNonce, p.nonce},
        {kFieldSig, p.sig},
    });
}

std::string build_open_payload(const RelayOpenPayload& p) {
    return canonical_json(nlohmann::json{
        {kFieldTo, p.to},
        {kFieldEphPub, p.eph_pub},
        {kFieldNonce, p.nonce},
        {kFieldSig, p.sig},
    });
}

std::string build_offer_payload(const RelayOfferPayload& p) {
    return canonical_json(nlohmann::json{
        {kFieldSid, p.sid},
        {kFieldFrom, p.from},
        {kFieldFromPub, p.from_pub},
        {kFieldEphPub, p.eph_pub},
        {kFieldNonce, p.nonce},
        {kFieldSig, p.sig},
    });
}

std::string build_accept_payload(const RelayAcceptPayload& p) {
    return canonical_json(nlohmann::json{
        {kFieldSid, p.sid},
        {kFieldEphPub, p.eph_pub},
        {kFieldNonce, p.nonce},
        {kFieldSig, p.sig},
    });
}

std::string build_opened_payload(const RelayOpenedPayload& p) {
    return canonical_json(nlohmann::json{
        {kFieldSid, p.sid},
        {kFieldTo, p.to},
        {kFieldFromPub, p.to_pub},
        {kFieldEphPub, p.eph_pub},
        {kFieldNonce, p.nonce},
        {kFieldSig, p.sig},
    });
}

std::string build_close_payload(const RelayClosePayload& p) {
    return canonical_json(nlohmann::json{
        {kFieldSid, p.sid},
        {kFieldReason, p.reason},
    });
}

std::optional<RelayIdentPayload> parse_ident_payload(
    const std::string& json) {
    try {
        const auto j = nlohmann::json::parse(json);
        if (!has_string_fields(
                j, {kFieldNodeId, kFieldPubkey, kFieldNonce, kFieldSig})) {
            return std::nullopt;
        }
        return RelayIdentPayload{j.at(kFieldNodeId), j.at(kFieldPubkey),
                                 j.at(kFieldNonce), j.at(kFieldSig)};
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<RelayOpenPayload> parse_open_payload(const std::string& json) {
    try {
        const auto j = nlohmann::json::parse(json);
        if (!has_string_fields(
                j, {kFieldTo, kFieldEphPub, kFieldNonce, kFieldSig})) {
            return std::nullopt;
        }
        return RelayOpenPayload{j.at(kFieldTo), j.at(kFieldEphPub),
                                j.at(kFieldNonce), j.at(kFieldSig)};
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<RelayOfferPayload> parse_offer_payload(
    const std::string& json) {
    try {
        const auto j = nlohmann::json::parse(json);
        if (!has_string_fields(j, {kFieldSid, kFieldFrom, kFieldFromPub,
                                   kFieldEphPub, kFieldNonce, kFieldSig})) {
            return std::nullopt;
        }
        return RelayOfferPayload{j.at(kFieldSid), j.at(kFieldFrom),
                                 j.at(kFieldFromPub), j.at(kFieldEphPub),
                                 j.at(kFieldNonce), j.at(kFieldSig)};
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<RelayAcceptPayload> parse_accept_payload(
    const std::string& json) {
    try {
        const auto j = nlohmann::json::parse(json);
        if (!has_string_fields(
                j, {kFieldSid, kFieldEphPub, kFieldNonce, kFieldSig})) {
            return std::nullopt;
        }
        return RelayAcceptPayload{j.at(kFieldSid), j.at(kFieldEphPub),
                                  j.at(kFieldNonce), j.at(kFieldSig)};
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<RelayOpenedPayload> parse_opened_payload(
    const std::string& json) {
    try {
        const auto j = nlohmann::json::parse(json);
        if (!has_string_fields(j, {kFieldSid, kFieldTo, kFieldFromPub,
                                   kFieldEphPub, kFieldNonce, kFieldSig})) {
            return std::nullopt;
        }
        return RelayOpenedPayload{j.at(kFieldSid), j.at(kFieldTo),
                                  j.at(kFieldFromPub), j.at(kFieldEphPub),
                                  j.at(kFieldNonce), j.at(kFieldSig)};
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<RelayClosePayload> parse_close_payload(
    const std::string& json) {
    try {
        const auto j = nlohmann::json::parse(json);
        if (!has_string_fields(j, {kFieldSid, kFieldReason})) {
            return std::nullopt;
        }
        return RelayClosePayload{j.at(kFieldSid), j.at(kFieldReason)};
    } catch (...) {
        return std::nullopt;
    }
}

std::string build_ident_ack_payload() {
    return canonical_json(nlohmann::json{{kFieldStatus, kRelayIdentAckStatus}});
}

bool parse_ident_ack_payload(const std::string& json) {
    try {
        const auto j = nlohmann::json::parse(json);
        return j.is_object() && j.contains(kFieldStatus) &&
               j.at(kFieldStatus).is_string() &&
               j.at(kFieldStatus).get<std::string>() == kRelayIdentAckStatus;
    } catch (...) {
        return false;
    }
}

std::string build_opened_ack_payload(const std::string& sid) {
    return canonical_json(nlohmann::json{{kFieldSid, sid}});
}

std::optional<std::string> parse_opened_ack_payload(const std::string& json) {
    try {
        const auto j = nlohmann::json::parse(json);
        if (!has_string_fields(j, {kFieldSid})) {
            return std::nullopt;
        }
        return j.at(kFieldSid).get<std::string>();
    } catch (...) {
        return std::nullopt;
    }
}

std::string open_signing_params(const RelayOpenPayload& p) {
    return canonical_json(nlohmann::json{
        {kFieldTo, p.to},
        {kFieldEphPub, p.eph_pub},
        {kFieldNonce, p.nonce},
    });
}

std::string accept_signing_params(const RelayAcceptPayload& p) {
    return canonical_json(nlohmann::json{
        {kFieldSid, p.sid},
        {kFieldEphPub, p.eph_pub},
        {kFieldNonce, p.nonce},
    });
}

std::string ident_signing_params(const RelayIdentPayload& p) {
    return canonical_json(nlohmann::json{{kFieldNodeId, p.node_id}});
}

std::vector<uint8_t> relay_frame_nonce(uint8_t direction, uint64_t counter) {
    std::vector<uint8_t> out(12);
    out[0] = 0;
    out[1] = 0;
    out[2] = 0;
    out[3] = direction;
    out[4] = static_cast<uint8_t>(counter >> 56);
    out[5] = static_cast<uint8_t>(counter >> 48);
    out[6] = static_cast<uint8_t>(counter >> 40);
    out[7] = static_cast<uint8_t>(counter >> 32);
    out[8] = static_cast<uint8_t>(counter >> 24);
    out[9] = static_cast<uint8_t>(counter >> 16);
    out[10] = static_cast<uint8_t>(counter >> 8);
    out[11] = static_cast<uint8_t>(counter);
    return out;
}

std::vector<uint8_t> derive_relay_session_key(
    const std::vector<uint8_t>& x25519_shared, const std::string& node_a,
    const std::string& node_b) {
    if (x25519_shared.size() != 32) {
        return {};
    }
    const std::string& lo = node_a < node_b ? node_a : node_b;
    const std::string& hi = node_a < node_b ? node_b : node_a;
    // salt = sha256(min||max)（设计 §3）；sha256_hex 输出 hex，回字节形态
    const std::vector<uint8_t> salt = SwarmCrypto::hex_to_bytes(
        SwarmCrypto::sha256_hex(lo + hi));
    const std::vector<uint8_t> info(kRelayKdfInfo,
                                    kRelayKdfInfo + std::strlen(kRelayKdfInfo));
    return SwarmCrypto::hkdf_sha256(x25519_shared, salt, info, 32);
}

}  // namespace falcon::swarm
