#pragma once

// ============================================================================
// SwarmRelayProto：relay 转发线协议（DDC-003）
// （docs/design/swarm-relay-forwarding.md §2-§3 单一事实源）
//
// 帧格式：每条 WS 二进制消息恰好承载一帧
//   u32be total_len | u8 type | u16be sid_len | sid | payload
// total_len 覆盖其后全部字节（type 起到 payload 止）。
//
// 控制帧 payload 是 JSON（nlohmann canonical dump：键排序 + 紧凑），
// 签名复用 §8.1 signing_payload（method + "\n" + nonce + "\n" + sha256）。
// DATA 帧 payload 是端到端 AEAD 密文（ct||tag16），服务端只读 sid 路由。
// ============================================================================

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace falcon::swarm {

// 帧类型常量（docs/design/swarm-relay-forwarding.md §2 类型表）
constexpr uint8_t kRelayTypeIdent = 0x01;   // 端→服：绑定连接身份
constexpr uint8_t kRelayTypeOpen = 0x02;    // 发起端→服：请求会话
constexpr uint8_t kRelayTypeOffer = 0x03;   // 服→接受端：转交签名材料
constexpr uint8_t kRelayTypeAccept = 0x04;  // 接受端→服：同意 + 临时公钥
constexpr uint8_t kRelayTypeOpened = 0x05;  // 服→两端：会话 ACTIVE
constexpr uint8_t kRelayTypeData = 0x06;    // 双端：密文转发
constexpr uint8_t kRelayTypeClose = 0x07;   // 双向：会话拆除

// type + sid_len 的最小帧体（不含 total_len 前缀）
constexpr std::size_t kRelayFrameBodyMin = 3;
// total_len 前缀 + 最小帧体
constexpr std::size_t kRelayFrameWireMin = 4 + kRelayFrameBodyMin;
// 会话 ID 形状上界（"s-" + hex32 = 34；留裕量防畸形长 sid 撑帧）
constexpr std::size_t kRelaySidMaxLen = 64;

// 签名方法常量（nonce 槽位语义与 announce 同形，帧内自带 nonce）
constexpr const char* kRelayMethodIdent = "falcon.swarm.relayIdent";
constexpr const char* kRelayMethodOpen = "falcon.swarm.relayOpen";
constexpr const char* kRelayMethodAccept = "falcon.swarm.relayAccept";
// 状态查询方法（信令面 JSON-RPC，Bearer 门）
constexpr const char* kRelayMethodStatus = "falcon.swarm.relayStatus";

// CLOSE reason 常量（§2 类型表）
constexpr const char* kRelayCloseReasonClosed = "closed";
constexpr const char* kRelayCloseReasonCongestion = "congestion";
constexpr const char* kRelayCloseReasonIdle = "idle";
constexpr const char* kRelayCloseReasonRejected = "rejected";
constexpr const char* kRelayCloseReasonBadframe = "badframe";

struct RelayFrame {
    uint8_t type = 0;
    std::string sid;
    std::vector<uint8_t> payload;
};

// 编码整帧（含 total_len 前缀）；sid 超 kRelaySidMaxLen 返回空
std::vector<uint8_t> encode_relay_frame(const RelayFrame& frame);

// 严格解码：data 从 total_len 前缀起，长度必须与前缀自洽且无尾随字节
bool decode_relay_frame(const uint8_t* data, std::size_t len,
                        RelayFrame& out);

// ---- 控制帧 payload（JSON 形状）----

struct RelayIdentPayload {
    std::string node_id;
    std::string pubkey;  // DER(SPKI) hex（§8.1 编码定案）
    std::string nonce;
    std::string sig;
};

struct RelayOpenPayload {
    std::string to;       // 目标节点指纹
    std::string eph_pub;  // 临时 X25519 公钥 hex（64 字符）
    std::string nonce;
    std::string sig;      // 覆盖 canonical({to, eph_pub, nonce})
};

struct RelayOfferPayload {
    std::string sid;
    std::string from;     // 发起端指纹
    std::string from_pub;  // 发起端 Ed25519 公钥 DER hex
    std::string eph_pub;  // 发起端临时 X25519 公钥 hex
    std::string nonce;
    std::string sig;      // 发起端 OPEN 签名（服务端原样转交）
};

struct RelayAcceptPayload {
    std::string sid;
    std::string eph_pub;
    std::string nonce;
    std::string sig;      // 覆盖 canonical({sid, eph_pub, nonce})
};

struct RelayOpenedPayload {
    std::string sid;
    std::string to;       // 仅发给发起端：接受端指纹
    std::string to_pub;   // 仅发给发起端：接受端 Ed25519 公钥 DER hex
    std::string eph_pub;  // 仅发给发起端：接受端临时 X25519 公钥 hex
    std::string nonce;    // 仅发给发起端：接受端签名 nonce
    std::string sig;      // 仅发给发起端：接受端签名
};

struct RelayClosePayload {
    std::string sid;
    std::string reason;
};

std::string build_ident_payload(const RelayIdentPayload& p);
std::string build_open_payload(const RelayOpenPayload& p);
std::string build_offer_payload(const RelayOfferPayload& p);
std::string build_accept_payload(const RelayAcceptPayload& p);
std::string build_opened_payload(const RelayOpenedPayload& p);
std::string build_close_payload(const RelayClosePayload& p);

std::optional<RelayIdentPayload> parse_ident_payload(const std::string& json);
std::optional<RelayOpenPayload> parse_open_payload(const std::string& json);
std::optional<RelayOfferPayload> parse_offer_payload(const std::string& json);
std::optional<RelayAcceptPayload> parse_accept_payload(const std::string& json);
std::optional<RelayOpenedPayload> parse_opened_payload(
    const std::string& json);
std::optional<RelayClosePayload> parse_close_payload(const std::string& json);

// ---- 服务端回执（ACK 形态）----
// IDENT 绑定成功回执：{"status":"bound"}；客户端收到后才发 OPEN
constexpr const char* kRelayIdentAckStatus = "bound";
std::string build_ident_ack_payload();
bool parse_ident_ack_payload(const std::string& json);

// OPENED 极简回执（发给接受端，仅 {"sid":...}；发起端收全量形态）
std::string build_opened_ack_payload(const std::string& sid);
std::optional<std::string> parse_opened_ack_payload(const std::string& json);

// OPEN 签名覆盖面：canonical({to, eph_pub, nonce})
std::string open_signing_params(const RelayOpenPayload& p);
// ACCEPT 签名覆盖面：canonical({sid, eph_pub, nonce})
std::string accept_signing_params(const RelayAcceptPayload& p);
// IDENT 签名覆盖面：canonical({node_id})
std::string ident_signing_params(const RelayIdentPayload& p);

// ---- AEAD nonce（§3）----

// 方向标签：0x01 = 发起端→接受端，0x02 = 反向
constexpr uint8_t kRelayDirInitiatorToAcceptor = 0x01;
constexpr uint8_t kRelayDirAcceptorToInitiator = 0x02;

// 12B AEAD nonce = 4B 方向标签 + 8B u64be 计数器（每方向单调递增）
std::vector<uint8_t> relay_frame_nonce(uint8_t direction,
                                       uint64_t counter);

// HKDF info 常量（§3 密钥派生）
constexpr const char* kRelayKdfInfo = "falcon/relay/v1";

// 会话密钥派生（§3 单一事实源，两端共用）：
// key = HKDF-SHA256(ikm=X25519 shared, salt=sha256(min(id_a,id_b)||max(...)),
// info=kRelayKdfInfo, 32)。shared 须恰 32B（X25519 产物），否则返回空。
std::vector<uint8_t> derive_relay_session_key(
    const std::vector<uint8_t>& x25519_shared, const std::string& node_a,
    const std::string& node_b);

}  // namespace falcon::swarm
