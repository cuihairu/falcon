// ============================================================================
// relay 转发面单位测试（DDC-003，docs/design/swarm-relay-forwarding.md）
//
// 三块：
//   1. 端到端密钥原语：X25519（RFC 对照性质：双方推导一致 + 形状拒收）、
//      HKDF-SHA256（RFC 5869 A.1/A.3 向量）、AES-256-GCM（往返 + 篡改拒收）
//   2. 帧编解码与控制载荷：往返 / 截断 / 长度前缀不自洽 / sid 超限拒收
//   3. SwarmRelayState：绑定/会话生命周期/限速/超时清扫/计数器（注入 now，
//      fd 为假句柄——状态层零 socket）
// ============================================================================

#include <gtest/gtest.h>

#include "common/swarm_crypto.hpp"
#include "common/swarm_protocol.hpp"
#include "common/swarm_relay_proto.hpp"
#include "rdv/swarm_relay_state.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace falcon::swarm {

namespace {

using Clock = SwarmRelayState::Clock;

std::string hex_of(std::size_t n, unsigned char value) {
    const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(n * 2);
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(digits[value >> 4]);
        out.push_back(digits[value & 0x0F]);
    }
    return out;
}

std::vector<uint8_t> bytes_from_hex(const std::string& hex) {
    return SwarmCrypto::hex_to_bytes(hex);
}

// RFC 5869 测试向量（rfc-editor.org/rfc/rfc5869.txt A.1/A.3 原文实抄；
// 程序侧只做 hex→bytes 判等，不手抄字节）
constexpr const char* kRfc5869Tc1Okm =
    "3cb25f25faacd57a90434f64d0362f2a"
    "2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
    "34007208d5b887185865";
constexpr const char* kRfc5869Tc3Okm =
    "8da4e775a563c18f715f802a063c5a31"
    "b8a11f5c5ee1879ec3454e5f3c738d2d"
    "9d201395faa4b61a96c8";

// SwarmRelayState 测试夹具：真句柄位形的节点三件套 + 注入时钟
struct RelayNodes {
    std::string a = hex_of(16, 0xAA);  // node_id 形状（hex32）
    std::string b = hex_of(16, 0xBB);
    std::string c = hex_of(16, 0xCC);
    std::string pubkey = hex_of(44, 0x11);  // pubkey 形状（hex88）
};

SwarmRelayState make_state(SwarmRelayConfig cfg, bool registered = true) {
    return SwarmRelayState(cfg, [registered](const std::string&) {
        return registered;
    });
}

// 建一条 ACTIVE 会话的便捷路径；返回 sid
std::string activate_session(SwarmRelayState& st, const RelayNodes& n,
                             int a_fd, int b_fd, Clock::time_point now) {
    EXPECT_EQ(st.bind_connection(a_fd, n.a, n.pubkey),
              SwarmRelayState::BindError::kOk);
    EXPECT_EQ(st.bind_connection(b_fd, n.b, n.pubkey),
              SwarmRelayState::BindError::kOk);
    std::string sid;
    EXPECT_EQ(st.create_pending(n.a, n.b, now, sid),
              SwarmRelayState::OpenError::kOk);
    EXPECT_FALSE(sid.empty());
    EXPECT_TRUE(st.confirm_pending(sid, n.b));
    return sid;
}

}  // namespace

// ============================================================================
// 1. 端到端密钥原语
// ============================================================================

TEST(SwarmRelayCrypto, X25519SharedSecretSymmetric) {
    const auto a = SwarmCrypto::generate_x25519_keypair();
    const auto b = SwarmCrypto::generate_x25519_keypair();
    ASSERT_EQ(a.private_key.size(), 32u);
    ASSERT_EQ(a.public_key.size(), 32u);
    ASSERT_EQ(b.private_key.size(), 32u);
    ASSERT_EQ(b.public_key.size(), 32u);
    const std::vector<uint8_t> ab = SwarmCrypto::x25519_derive(a.private_key, b.public_key);
    const std::vector<uint8_t> ba = SwarmCrypto::x25519_derive(b.private_key, a.public_key);
    ASSERT_EQ(ab.size(), 32u);
    EXPECT_EQ(ab, ba);
}

TEST(SwarmRelayCrypto, X25519RejectsBadShapes) {
    const auto a = SwarmCrypto::generate_x25519_keypair();
    EXPECT_TRUE(SwarmCrypto::x25519_derive({}, a.public_key).empty());
    EXPECT_TRUE(SwarmCrypto::x25519_derive(a.private_key, {}).empty());
    EXPECT_TRUE(SwarmCrypto::x25519_derive(a.private_key,
                                           std::vector<uint8_t>(31, 1))
                    .empty());
}

TEST(SwarmRelayCrypto, X25519SelfExchangeMatches) {
    // 同一密钥对自交换（RFC 7748 推荐 X25519(k, k·G) 平滑性烟雾）
    const auto a = SwarmCrypto::generate_x25519_keypair();
    const std::vector<uint8_t> self1 =
        SwarmCrypto::x25519_derive(a.private_key, a.public_key);
    const std::vector<uint8_t> self2 =
        SwarmCrypto::x25519_derive(a.private_key, a.public_key);
    ASSERT_EQ(self1.size(), 32u);
    EXPECT_EQ(self1, self2);
}

TEST(SwarmRelayCrypto, HkdfSha256Rfc5869Vector1) {
    // A.1：IKM=0x0b×22, salt=000102...0c, info=f0f1...f9, L=42
    const std::vector<uint8_t> ikm(22, 0x0b);
    std::vector<uint8_t> salt;
    for (uint8_t i = 0; i < 13; ++i) salt.push_back(i);
    std::vector<uint8_t> info;
    for (uint8_t i = 0xF0; i <= 0xF9; ++i) info.push_back(i);
    const std::vector<uint8_t> okm =
        SwarmCrypto::hkdf_sha256(ikm, salt, info, 42);
    ASSERT_EQ(okm.size(), 42u);
    EXPECT_EQ(bytes_from_hex(kRfc5869Tc1Okm), okm);
}

TEST(SwarmRelayCrypto, HkdfSha256Rfc5869Vector3ZeroSaltInfo) {
    // A.3：IKM=0x0b×22, salt/info 空, L=42
    const std::vector<uint8_t> ikm(22, 0x0b);
    const std::vector<uint8_t> okm =
        SwarmCrypto::hkdf_sha256(ikm, {}, {}, 42);
    ASSERT_EQ(okm.size(), 42u);
    EXPECT_EQ(bytes_from_hex(kRfc5869Tc3Okm), okm);
}

TEST(SwarmRelayCrypto, HkdfOutputLengthHonored) {
    const std::vector<uint8_t> ikm(22, 0x0b);
    std::vector<uint8_t> salt;
    for (uint8_t i = 0; i < 13; ++i) salt.push_back(i);
    std::vector<uint8_t> info;
    for (uint8_t i = 0xF0; i <= 0xF9; ++i) info.push_back(i);
    const std::vector<uint8_t> okm42 =
        SwarmCrypto::hkdf_sha256(ikm, salt, info, 42);
    const std::vector<uint8_t> okm32 =
        SwarmCrypto::hkdf_sha256(ikm, salt, info, 32);
    ASSERT_EQ(okm32.size(), 32u);
    // RFC 5869 §2.3：前 L 字节与完整输出前缀一致
    EXPECT_EQ(0, std::memcmp(okm32.data(), okm42.data(), 32));
    EXPECT_TRUE(SwarmCrypto::hkdf_sha256(ikm, salt, info, 0).empty());
}

TEST(SwarmRelayCrypto, AesGcmRoundtripAndTamperRejection) {
    std::vector<uint8_t> key(32, 0x5A);
    std::vector<uint8_t> nonce(12, 0x01);
    const std::vector<uint8_t> plaintext = {1, 2, 3, 4, 5};
    const std::vector<uint8_t> ct =
        SwarmCrypto::aes256gcm_seal(key, nonce, plaintext);
    // ct || tag16
    ASSERT_EQ(ct.size(), plaintext.size() + 16u);

    const std::vector<uint8_t> opened =
        SwarmCrypto::aes256gcm_open(key, nonce, ct);
    EXPECT_EQ(plaintext, opened);

    // 密文篡改 → 认证失败 → 空
    std::vector<uint8_t> tampered = ct;
    tampered[0] ^= 0x01;
    EXPECT_TRUE(SwarmCrypto::aes256gcm_open(key, nonce, tampered).empty());

    // 标签篡改 → 认证失败 → 空
    std::vector<uint8_t> bad_tag = ct;
    bad_tag.back() ^= 0x80;
    EXPECT_TRUE(SwarmCrypto::aes256gcm_open(key, nonce, bad_tag).empty());

    // 错密钥 / 错 nonce → 空
    std::vector<uint8_t> wrong_key(32, 0x5B);
    EXPECT_TRUE(SwarmCrypto::aes256gcm_open(wrong_key, nonce, ct).empty());
    std::vector<uint8_t> wrong_nonce = nonce;
    wrong_nonce[11] ^= 0x01;
    EXPECT_TRUE(SwarmCrypto::aes256gcm_open(key, wrong_nonce, ct).empty());

    // 形状门：短于 tag 的输入 → 空
    EXPECT_TRUE(
        SwarmCrypto::aes256gcm_open(key, nonce, std::vector<uint8_t>(15, 0))
            .empty());
    EXPECT_TRUE(
        SwarmCrypto::aes256gcm_open(key, nonce, std::vector<uint8_t>()).empty());
}

TEST(SwarmRelayCrypto, AesGcmEmptyPlaintextRoundtrip) {
    std::vector<uint8_t> key(32, 0x01);
    std::vector<uint8_t> nonce(12, 0x02);
    const std::vector<uint8_t> ct =
        SwarmCrypto::aes256gcm_seal(key, nonce, {});
    ASSERT_EQ(ct.size(), 16u);  // 只有 tag
    EXPECT_TRUE(SwarmCrypto::aes256gcm_open(key, nonce, ct).empty());
}

// ============================================================================
// 2. 帧编解码与控制载荷
// ============================================================================

TEST(SwarmRelayFrame, NonceLayoutDirectionAndCounter) {
    const std::vector<uint8_t> n =
        relay_frame_nonce(kRelayDirInitiatorToAcceptor, 0x0102030405060708ULL);
    ASSERT_EQ(n.size(), 12u);
    EXPECT_EQ(n[0], 0);
    EXPECT_EQ(n[1], 0);
    EXPECT_EQ(n[2], 0);
    EXPECT_EQ(n[3], kRelayDirInitiatorToAcceptor);
    for (std::size_t i = 0; i < 8; ++i) {
        EXPECT_EQ(n[4 + i],
                  static_cast<uint8_t>((0x0102030405060708ULL >> (56 - 8 * static_cast<int>(i))) &
                                       0xFF));
    }
    // 两方向不同 nonce（nonce 复用 = AEAD 灾难，此断言钉死方向隔离）
    EXPECT_NE(relay_frame_nonce(kRelayDirInitiatorToAcceptor, 7),
              relay_frame_nonce(kRelayDirAcceptorToInitiator, 7));
}

TEST(SwarmRelayFrame, CodecRoundtrip) {
    for (uint8_t type = kRelayTypeIdent; type <= kRelayTypeClose; ++type) {
        RelayFrame in;
        in.type = type;
        in.sid = "s-0011223344556677889900aabbccddeeff";
        in.payload = {0xDE, 0xAD, 0xBE, 0xEF};
        const std::vector<uint8_t> wire = encode_relay_frame(in);
        ASSERT_FALSE(wire.empty()) << "type=" << static_cast<int>(type);
        RelayFrame out;
        ASSERT_TRUE(decode_relay_frame(wire.data(), wire.size(), out));
        EXPECT_EQ(out.type, type);
        EXPECT_EQ(out.sid, in.sid);
        EXPECT_EQ(out.payload, in.payload);
    }
}

TEST(SwarmRelayFrame, CodecEmptySidAndPayload) {
    RelayFrame in;
    in.type = kRelayTypeIdent;  // IDENT 无 sid（绑定前）
    const std::vector<uint8_t> wire = encode_relay_frame(in);
    ASSERT_FALSE(wire.empty());
    RelayFrame out;
    ASSERT_TRUE(decode_relay_frame(wire.data(), wire.size(), out));
    EXPECT_EQ(out.type, kRelayTypeIdent);
    EXPECT_TRUE(out.sid.empty());
    EXPECT_TRUE(out.payload.empty());
}

TEST(SwarmRelayFrame, CodecSidLengthBoundary) {
    RelayFrame in;
    in.type = kRelayTypeData;
    in.sid = std::string(kRelaySidMaxLen, 'a');
    in.payload = {1};
    auto wire = encode_relay_frame(in);
    ASSERT_FALSE(wire.empty());
    RelayFrame out;
    ASSERT_TRUE(decode_relay_frame(wire.data(), wire.size(), out));

    in.sid = std::string(kRelaySidMaxLen + 1, 'a');
    EXPECT_TRUE(encode_relay_frame(in).empty());  // 超限拒编
}

TEST(SwarmRelayFrame, CodecRejectsTruncationAndLenMismatch) {
    RelayFrame in;
    in.type = kRelayTypeData;
    in.sid = "s-abc";
    in.payload = {1, 2, 3};
    const std::vector<uint8_t> wire = encode_relay_frame(in);
    ASSERT_FALSE(wire.empty());

    RelayFrame out;
    // 逐级截断全拒
    for (std::size_t cut = 1; cut < wire.size(); ++cut) {
        EXPECT_FALSE(decode_relay_frame(wire.data(), cut, out))
            << "cut=" << cut;
    }
    // 长度前缀不自洽（尾部多一字节）
    std::vector<uint8_t> trailing = wire;
    trailing.push_back(0x00);
    EXPECT_FALSE(decode_relay_frame(trailing.data(), trailing.size(), out));
    // 前缀改为超大
    std::vector<uint8_t> lied = wire;
    lied[0] = 0x7F;
    EXPECT_FALSE(decode_relay_frame(lied.data(), lied.size(), out));
    // sid_len 谎报超限
    std::vector<uint8_t> sidlied = wire;
    sidlied[5] = 0xFF;
    EXPECT_FALSE(decode_relay_frame(sidlied.data(), sidlied.size(), out));
    // 空输入
    EXPECT_FALSE(decode_relay_frame(nullptr, 0, out));
}

TEST(SwarmRelayPayload, IdentRoundtripAndRejects) {
    RelayIdentPayload in{"aa", "pub", "nonce", "sig"};
    const std::string body = build_ident_payload(in);
    const auto out = parse_ident_payload(body);
    ASSERT_TRUE(out.has_value());
    EXPECT_EQ(out->node_id, "aa");
    EXPECT_EQ(out->pubkey, "pub");
    EXPECT_EQ(out->nonce, "nonce");
    EXPECT_EQ(out->sig, "sig");
    EXPECT_FALSE(parse_ident_payload("not json").has_value());
    EXPECT_FALSE(parse_ident_payload("{}").has_value());
    EXPECT_FALSE(parse_ident_payload("[]").has_value());
    // 缺一个字段即拒
    EXPECT_FALSE(
        parse_ident_payload(R"({"node_id":"aa","pubkey":"p","nonce":"n"})")
            .has_value());
}

TEST(SwarmRelayPayload, OpenAcceptOpenedRoundtrip) {
    RelayOpenPayload open{"target", "eph", "n1", "s1"};
    auto parsed = parse_open_payload(build_open_payload(open));
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->to, "target");
    EXPECT_EQ(parsed->eph_pub, "eph");
    EXPECT_EQ(parsed->nonce, "n1");
    EXPECT_EQ(parsed->sig, "s1");
    EXPECT_FALSE(parse_open_payload("{\"to\":\"t\"}").has_value());

    RelayAcceptPayload accept{"sid1", "eph2", "n2", "s2"};
    auto parsed_a = parse_accept_payload(build_accept_payload(accept));
    ASSERT_TRUE(parsed_a.has_value());
    EXPECT_EQ(parsed_a->sid, "sid1");
    EXPECT_EQ(parsed_a->eph_pub, "eph2");
    EXPECT_FALSE(parse_accept_payload("garbage").has_value());

    RelayOpenedPayload opened{"sid2", "peer", "peerpub", "eph3", "n3", "s3"};
    auto po = parse_opened_payload(build_opened_payload(opened));
    ASSERT_TRUE(po.has_value());
    EXPECT_EQ(po->sid, "sid2");
    EXPECT_EQ(po->to, "peer");
    EXPECT_EQ(po->to_pub, "peerpub");
    EXPECT_EQ(po->eph_pub, "eph3");
    EXPECT_EQ(po->nonce, "n3");
    EXPECT_EQ(po->sig, "s3");
    EXPECT_FALSE(parse_opened_payload("{}").has_value());
}

TEST(SwarmRelayPayload, OfferCloseAckRoundtrip) {
    RelayOfferPayload offer{"sid", "from", "frompub", "eph", "n", "s"};
    auto parsed = parse_offer_payload(build_offer_payload(offer));
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->from_pub, "frompub");
    EXPECT_FALSE(parse_offer_payload("[]").has_value());

    RelayClosePayload close{"sid9", "idle"};
    auto pc = parse_close_payload(build_close_payload(close));
    ASSERT_TRUE(pc.has_value());
    EXPECT_EQ(pc->sid, "sid9");
    EXPECT_EQ(pc->reason, "idle");
    EXPECT_FALSE(parse_close_payload("{\"sid\":\"x\"}").has_value());

    EXPECT_TRUE(parse_ident_ack_payload(build_ident_ack_payload()));
    EXPECT_FALSE(parse_ident_ack_payload("{\"status\":\"other\"}"));
    EXPECT_FALSE(parse_ident_ack_payload("junk"));

    auto ack = parse_opened_ack_payload(build_opened_ack_payload("sidX"));
    ASSERT_TRUE(ack.has_value());
    EXPECT_EQ(*ack, "sidX");
    EXPECT_FALSE(parse_opened_ack_payload("{}").has_value());
}

TEST(SwarmRelayPayload, SigningParamsExcludeSigAndNonce) {
    // 签名覆盖面 = canonical({业务字段})，nonce 走 signing_payload 独立位、
    // sig 不自签——这三者缺一不可（覆盖错 = 可重放/可改包）
    RelayOpenPayload p{"to", "eph", "n", "sig"};
    const nlohmann::json j = nlohmann::json::parse(open_signing_params(p));
    EXPECT_TRUE(j.contains("to"));
    EXPECT_TRUE(j.contains("eph_pub"));
    EXPECT_TRUE(j.contains("nonce"));
    EXPECT_FALSE(j.contains("sig"));
}

TEST(SwarmRelayPayload, IdentSigningParamsShape) {
    RelayIdentPayload i{"node", "pub", "n", "sig"};
    const nlohmann::json ij = nlohmann::json::parse(ident_signing_params(i));
    ASSERT_TRUE(ij.is_object());
    EXPECT_EQ(ij.size(), 1u);
    EXPECT_EQ(ij.value("node_id", ""), "node");
}

TEST(SwarmRelayKeyDerive, SessionKeySymmetricAcrossNodeOrder) {
    const auto a = SwarmCrypto::generate_x25519_keypair();
    const auto b = SwarmCrypto::generate_x25519_keypair();
    const std::vector<uint8_t> shared =
        SwarmCrypto::x25519_derive(a.private_key, b.public_key);
    const std::vector<uint8_t> k1 =
        derive_relay_session_key(shared, "node-a", "node-b");
    const std::vector<uint8_t> k2 =
        derive_relay_session_key(shared, "node-b", "node-a");
    ASSERT_EQ(k1.size(), 32u);
    EXPECT_EQ(k1, k2);  // 两端各自 HKDF 必得同一会话密钥
    EXPECT_TRUE(
        derive_relay_session_key(std::vector<uint8_t>(31, 0), "a", "b").empty());
    // 不同会话（不同 DH）不得同钥
    const auto c = SwarmCrypto::generate_x25519_keypair();
    const std::vector<uint8_t> shared2 =
        SwarmCrypto::x25519_derive(a.private_key, c.public_key);
    EXPECT_NE(derive_relay_session_key(shared2, "node-a", "node-b"), k1);
}

// ============================================================================
// 3. SwarmRelayState（注入 now；假 fd）
// ============================================================================

TEST(SwarmRelayStateTest, BindShapesAndGates) {
    RelayNodes n;
    SwarmRelayState st = make_state({});
    const auto t0 = Clock::now();

    // 未注册身份拒
    SwarmRelayState unreg = make_state({}, false);
    EXPECT_EQ(unreg.bind_connection(1, n.a, n.pubkey),
              SwarmRelayState::BindError::kNotRegistered);

    EXPECT_EQ(st.bind_connection(1, n.a, n.pubkey),
              SwarmRelayState::BindError::kOk);
    // 形状门
    EXPECT_EQ(st.bind_connection(2, "short", n.pubkey),
              SwarmRelayState::BindError::kBadIdentity);
    EXPECT_EQ(st.bind_connection(2, n.b, std::string(87, 'a')),
              SwarmRelayState::BindError::kBadIdentity);
    // 同 fd 重复绑定
    EXPECT_EQ(st.bind_connection(1, n.b, n.pubkey),
              SwarmRelayState::BindError::kFdBusy);
    // 同身份第二连接
    EXPECT_EQ(st.bind_connection(2, n.a, n.pubkey),
              SwarmRelayState::BindError::kNodeBusy);
    // 新身份新 fd 可绑
    EXPECT_EQ(st.bind_connection(3, n.b, n.pubkey),
              SwarmRelayState::BindError::kOk);
    // 路由查表
    EXPECT_EQ(st.fd_of_node(n.a), 1);
    EXPECT_EQ(st.node_of_fd(3), n.b);
    EXPECT_EQ(st.pubkey_of_fd(1), n.pubkey);
    EXPECT_EQ(st.fd_of_node("nobody"), -1);
    (void)t0;
}

TEST(SwarmRelayStateTest, SessionLifecycleAndRoleGates) {
    RelayNodes n;
    SwarmRelayState st = make_state({});
    const auto now = Clock::now();
    ASSERT_EQ(st.bind_connection(1, n.a, n.pubkey),
              SwarmRelayState::BindError::kOk);
    ASSERT_EQ(st.bind_connection(2, n.b, n.pubkey),
              SwarmRelayState::BindError::kOk);

    std::string sid;
    EXPECT_EQ(st.create_pending(n.a, n.b, now, sid),
              SwarmRelayState::OpenError::kOk);
    EXPECT_TRUE(sid.rfind("s-", 0) == 0);
    EXPECT_TRUE(is_hex_string(sid.substr(2), 32));

    // 发起端自开自受拒
    std::string sid2;
    EXPECT_EQ(st.create_pending(n.a, n.a, now, sid2),
              SwarmRelayState::OpenError::kTargetOffline);

    // 未绑定发起端
    EXPECT_EQ(st.create_pending(n.c, n.b, now, sid2),
              SwarmRelayState::OpenError::kInitiatorUnbound);
    // 目标未绑 relay 连接
    ASSERT_EQ(st.bind_connection(4, n.c, n.pubkey),
              SwarmRelayState::BindError::kOk);
    std::string gone;
    EXPECT_EQ(st.create_pending(n.a, "nobody", now, gone),
              SwarmRelayState::OpenError::kTargetOffline);

    // PENDING 期角色门：发起端冒充接受端确认拒
    EXPECT_FALSE(st.confirm_pending(sid, n.a));
    // 未知 sid 拒
    EXPECT_FALSE(st.confirm_pending("s-unknown", n.b));
    // 正确角色确认 → ACTIVE
    EXPECT_TRUE(st.confirm_pending(sid, n.b));
    // 重复确认拒
    EXPECT_FALSE(st.confirm_pending(sid, n.b));

    RelaySessionInfo info;
    ASSERT_TRUE(st.session_info(sid, info));
    EXPECT_EQ(info.initiator, n.a);
    EXPECT_EQ(info.acceptor, n.b);
    EXPECT_EQ(info.state, RelaySessionState::kActive);
    EXPECT_EQ(st.active_sessions(), 1u);
}

TEST(SwarmRelayStateTest, DataRoutingCountersAndRateLimit) {
    RelayNodes n;
    SwarmRelayConfig cfg;
    cfg.rate_frames_per_sec = 2;  // 低阈值：第三次即限
    SwarmRelayState st = make_state(cfg);
    const auto now = Clock::now();
    const std::string sid = activate_session(st, n, 1, 2, now);

    int peer = -1;
    EXPECT_EQ(st.record_data(sid, n.a, 100, now, peer),
              SwarmRelayState::DataResult::kOk);
    EXPECT_EQ(peer, 2);  // 对端 fd
    EXPECT_EQ(st.record_data(sid, n.b, 50, now, peer),
              SwarmRelayState::DataResult::kOk);
    EXPECT_EQ(peer, 1);

    RelaySessionInfo info;
    ASSERT_TRUE(st.session_info(sid, info));
    EXPECT_EQ(info.bytes_a2b, 100u);
    EXPECT_EQ(info.bytes_b2a, 50u);
    auto status = st.status_json(now);
    EXPECT_EQ(status["bytes_a2b"].get<uint64_t>(), 100u);
    EXPECT_EQ(status["bytes_b2a"].get<uint64_t>(), 50u);

    // 非成员（C 绑定后凑热闹）拒
    ASSERT_EQ(st.bind_connection(3, n.c, n.pubkey),
              SwarmRelayState::BindError::kOk);
    EXPECT_EQ(st.record_data(sid, n.c, 10, now, peer),
              SwarmRelayState::DataResult::kNotMember);

    // 未知会话
    EXPECT_EQ(st.record_data("s-unknown", n.a, 10, now, peer),
              SwarmRelayState::DataResult::kUnknownSession);

    // 限速：本窗口已过 2 帧，第 3 帧拒
    EXPECT_EQ(st.record_data(sid, n.a, 10, now, peer),
              SwarmRelayState::DataResult::kRateLimited);
    // 下一窗口恢复
    EXPECT_EQ(st.record_data(sid, n.a, 10, now + std::chrono::milliseconds(1001),
                             peer),
              SwarmRelayState::DataResult::kOk);
}

TEST(SwarmRelayStateTest, ExplicitCloseNotifiesPeerOnly) {
    RelayNodes n;
    SwarmRelayState st = make_state({});
    const auto now = Clock::now();
    const std::string sid = activate_session(st, n, 1, 2, now);

    // 非成员关不掉
    EXPECT_FALSE(st.close_session(sid, "closed", n.c).has_value());
    // 未知 sid
    EXPECT_FALSE(st.close_session("s-none", "closed", n.a).has_value());

    // 发起端关闭：派发单只带接受端 fd
    auto td = st.close_session(sid, kRelayCloseReasonClosed, n.a);
    ASSERT_TRUE(td.has_value());
    EXPECT_EQ(td->sid, sid);
    EXPECT_EQ(td->acceptor_fd, 2);
    EXPECT_EQ(td->initiator_fd, -1);
    EXPECT_EQ(st.active_sessions(), 0u);
    auto status = st.status_json(now);
    EXPECT_EQ(status["total_closed"].get<uint64_t>(), 1u);
    EXPECT_EQ(status["total_opened"].get<uint64_t>(), 1u);
    EXPECT_EQ(status["active"].get<std::size_t>(), 0u);

    // 二次关闭：会话已不在
    EXPECT_FALSE(st.close_session(sid, "closed", n.a).has_value());
}

TEST(SwarmRelayStateTest, UnbindCascadesTeardown) {
    RelayNodes n;
    SwarmRelayState st = make_state({});
    const auto now = Clock::now();
    const std::string sid = activate_session(st, n, 1, 2, now);

    // 发起端连接断开：级联拆除，派发单带接受端 fd + "closed"
    auto tds = st.unbind_connection(1);
    ASSERT_EQ(tds.size(), 1u);
    EXPECT_EQ(tds[0].sid, sid);
    EXPECT_EQ(tds[0].acceptor_fd, 2);
    EXPECT_EQ(tds[0].initiator_fd, -1);
    EXPECT_EQ(st.active_sessions(), 0u);
    EXPECT_EQ(st.fd_of_node(n.a), -1);
    // 会话已拆：b 的 record_data 未知会话
    int peer = -1;
    EXPECT_EQ(st.record_data(sid, n.b, 1, now, peer),
              SwarmRelayState::DataResult::kUnknownSession);
    // b 连接再断：无会话无派发
    EXPECT_TRUE(st.unbind_connection(2).empty());
}

TEST(SwarmRelayStateTest, SweepIdleAndPendingExpiry) {
    RelayNodes n;
    SwarmRelayConfig cfg;
    cfg.idle_timeout = std::chrono::seconds(5);
    cfg.offer_ttl = std::chrono::seconds(3);
    SwarmRelayState st = make_state(cfg);
    const auto now = Clock::now();

    // 会话 1：ACTIVE（fd 1↔2）
    ASSERT_EQ(st.bind_connection(1, n.a, n.pubkey),
              SwarmRelayState::BindError::kOk);
    ASSERT_EQ(st.bind_connection(2, n.b, n.pubkey),
              SwarmRelayState::BindError::kOk);
    std::string live;
    ASSERT_EQ(st.create_pending(n.a, n.b, now, live),
              SwarmRelayState::OpenError::kOk);
    ASSERT_TRUE(st.confirm_pending(live, n.b));
    int peer = -1;
    ASSERT_EQ(st.record_data(live, n.a, 10, now, peer),
              SwarmRelayState::DataResult::kOk);

    // 会话 2：PENDING 长期无人 ACCEPT（fd 3）
    ASSERT_EQ(st.bind_connection(3, n.c, n.pubkey),
              SwarmRelayState::BindError::kOk);
    std::string stale;
    ASSERT_EQ(st.create_pending(n.c, n.b, now, stale),
              SwarmRelayState::OpenError::kOk);

    // t+2s：都未到期
    EXPECT_TRUE(st.sweep(now + std::chrono::seconds(2)).empty());

    // t+4s：PENDING 过 offer_ttl 静默回收（无派发单）
    auto tds = st.sweep(now + std::chrono::seconds(4));
    EXPECT_TRUE(tds.empty());
    RelaySessionInfo info;
    EXPECT_FALSE(st.session_info(stale, info));  // 静默消失
    EXPECT_EQ(st.status_json(now + std::chrono::seconds(4))["sessions"].size(),
              1u);  // 只剩 ACTIVE

    // t+6s：ACTIVE 空闲超时 → 双端派发 CLOSE "idle" + 计数
    tds = st.sweep(now + std::chrono::seconds(6));
    ASSERT_EQ(tds.size(), 1u);
    EXPECT_EQ(tds[0].sid, live);
    EXPECT_EQ(tds[0].reason, std::string(kRelayCloseReasonIdle));
    EXPECT_EQ(tds[0].initiator_fd, 1);
    EXPECT_EQ(tds[0].acceptor_fd, 2);
    EXPECT_EQ(st.active_sessions(), 0u);
    auto status = st.status_json(now + std::chrono::seconds(6));
    EXPECT_EQ(status["idle_reclaims"].get<uint64_t>(), 1u);
    EXPECT_EQ(status["total_closed"].get<uint64_t>(), 1u);

    // 刷新 last_activity 后活过超时线（DATA 续命语义）
    std::string live2;
    ASSERT_EQ(st.create_pending(n.a, n.b,
                                now + std::chrono::seconds(6), live2),
              SwarmRelayState::OpenError::kOk);
    ASSERT_TRUE(st.confirm_pending(live2, n.b));
    ASSERT_EQ(st.record_data(live2, n.b, 5, now + std::chrono::seconds(10),
                             peer),
              SwarmRelayState::DataResult::kOk);
    EXPECT_TRUE(st.sweep(now + std::chrono::seconds(11)).empty());
    EXPECT_FALSE(st.sweep(now + std::chrono::seconds(16)).empty());
}

TEST(SwarmRelayStateTest, AuthRejectionCounter) {
    SwarmRelayState st = make_state({});
    st.note_auth_rejection();
    st.note_auth_rejection();
    EXPECT_EQ(st.status_json(Clock::now())["auth_rejections"]
                  .get<uint64_t>(),
              2u);
}

TEST(SwarmRelayStateTest, DiscardSessionSilent) {
    RelayNodes n;
    SwarmRelayState st = make_state({});
    const auto now = Clock::now();
    ASSERT_EQ(st.bind_connection(1, n.a, n.pubkey),
              SwarmRelayState::BindError::kOk);
    ASSERT_EQ(st.bind_connection(2, n.b, n.pubkey),
              SwarmRelayState::BindError::kOk);
    std::string sid;
    ASSERT_EQ(st.create_pending(n.a, n.b, now, sid),
              SwarmRelayState::OpenError::kOk);
    st.discard_session(sid);  // 竞态静默丢弃：无派发无计数
    EXPECT_EQ(st.status_json(now)["sessions"].size(), 0u);
    auto status = st.status_json(now);
    // total_opened 只在确认(OPENED)时计——受理未确认即丢弃，双零即「静默」
    EXPECT_EQ(status["total_opened"].get<uint64_t>(), 0u);
    EXPECT_EQ(status["total_closed"].get<uint64_t>(), 0u);
    EXPECT_FALSE(st.close_session(sid, "closed", n.a).has_value());
}

TEST(SwarmRelayStateTest, MaxSessionsGate) {
    RelayNodes n;
    SwarmRelayConfig cfg;
    cfg.max_sessions = 1;
    SwarmRelayState st = make_state(cfg);
    const auto now = Clock::now();
    ASSERT_EQ(st.bind_connection(1, n.a, n.pubkey),
              SwarmRelayState::BindError::kOk);
    ASSERT_EQ(st.bind_connection(2, n.b, n.pubkey),
              SwarmRelayState::BindError::kOk);
    std::string sid;
    ASSERT_EQ(st.create_pending(n.a, n.b, now, sid),
              SwarmRelayState::OpenError::kOk);
    std::string overflow;
    EXPECT_EQ(st.create_pending(n.a, n.b, now, overflow),
              SwarmRelayState::OpenError::kMaxSessions);
}

}  // namespace falcon::swarm
