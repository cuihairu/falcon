// ============================================================================
// relay 转发面回环测试（DDC-003）：真 SwarmRendezvousServer（/v1/relay 面）
// × 真 SwarmRelayClient × 裸 SwarmWsClient（测试侧独立组帧，防同 bug 自我
// 印证）。
//
// 覆盖：双向密文消息交换 / relayStatus 计数面 / 未签名 IDENT 与篡改签名
// OPEN 拒收 / 局外人 DATA 拒收 / 错密钥 DATA → 接收端本地拆除 / 目标离线
// OPEN 失败 / 空闲回收 / 限速拆除 / relay 关闭时 404 / 无 Bearer 拒绝。
// ============================================================================

#include "swarm_rdv_harness.hpp"

#include "client/swarm_relay_client.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "rdv/swarm_relay_state.hpp"

namespace falcon::swarm {

namespace {

using test::HttpRpcOutcome;
using test::SwarmRendezvousHarness;
using test::SwarmTestNode;
using test::SwarmWsClient;
using test::register_node_two_steps;
using test::wait_until;

// rdv 注册面 nonce 形状门：恒 16 lowercase hex（make_challenge_value 的
// hex32 过不了注册门——两个面的形状规范不同）
std::string reg_nonce() {
    const auto bytes = SwarmCrypto::random_bytes(8);
    return SwarmCrypto::bytes_to_hex(bytes.data(), bytes.size());
}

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

// relay 面 harness：短超时让超时路径秒级可观测
struct RelayHarnessConfigMaker {
    static test::HarnessConfig make(std::chrono::seconds idle,
                                    std::size_t rate = 0) {
        test::HarnessConfig cfg;
        cfg.server_token = "relay-tok";
        cfg.relay_enabled = true;
        cfg.relay_config.idle_timeout = idle;
        cfg.relay_config.offer_ttl = std::chrono::seconds(5);
        cfg.relay_config.rate_frames_per_sec = rate;
        return cfg;
    }
};

SwarmRelayClient::Config client_config(SwarmTestNode& node, std::uint16_t port,
                                       const std::string& bearer) {
    SwarmRelayClient::Config cfg;
    cfg.host = "127.0.0.1";
    cfg.port = port;
    cfg.bearer_token = bearer;
    cfg.private_seed = node.seed();
    cfg.public_key_der = node.pubkey_der();
    cfg.connect_timeout = std::chrono::milliseconds(2000);
    cfg.ident_timeout = std::chrono::milliseconds(2000);
    cfg.open_timeout = std::chrono::milliseconds(3000);
    cfg.ping_interval = std::chrono::milliseconds(1000);
    return cfg;
}

// 收集 message/closed 回调的线程安全接收器（锁外派发语义的观测面）
struct RelaySink {
    std::mutex m;
    std::condition_variable cv;
    std::vector<std::string> messages;
    std::vector<std::pair<std::string, std::string>> closed;  // (sid, reason)

    void on_message(const std::string&, const std::string& plaintext) {
        std::lock_guard<std::mutex> lock(m);
        messages.push_back(plaintext);
        cv.notify_all();
    }
    void on_closed(const std::string& sid, const std::string& reason) {
        std::lock_guard<std::mutex> lock(m);
        closed.emplace_back(sid, reason);
        cv.notify_all();
    }
    bool has_message(const std::string& want) {
        std::lock_guard<std::mutex> lock(m);
        for (const auto& s : messages) {
            if (s == want) return true;
        }
        return false;
    }
    bool wait_message(const std::string& want, int ms = 3000) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        std::unique_lock<std::mutex> lock(m);
        while (std::find(messages.begin(), messages.end(), want) ==
               messages.end()) {
            if (cv.wait_until(lock, deadline) == std::cv_status::timeout) {
                break;
            }
        }
        return std::find(messages.begin(), messages.end(), want) !=
               messages.end();
    }
    std::string closed_reason(const std::string& sid) {
        std::lock_guard<std::mutex> lock(m);
        for (const auto& c : closed) {
            if (c.first == sid) return c.second;
        }
        return "";
    }
};

// 裸 WS 上的 relay 帧收发（测试侧独立组帧：不经被测 client 代码）
std::string ws_relay_payload(SwarmWsClient& ws, int timeout_ms = 3000) {
    auto frame = ws.read_frame(timeout_ms);
    if (!frame.has_value()) return {};
    if (frame->opcode != 0x2) return {};  // 只认 BINARY
    return frame->payload;
}

// 裸 IDENT：签名材料测试侧独立组装（验签路径对拍）
bool raw_ident(SwarmWsClient& ws, SwarmTestNode& node) {
    RelayIdentPayload ident;
    ident.node_id = node.node_id();
    ident.pubkey = node.pubkey_hex();
    ident.nonce = make_challenge_value();
    ident.sig = SwarmCrypto::sign(
        node.seed(),
        signing_payload(kRelayMethodIdent, ident.nonce,
                        ident_signing_params(ident)));
    RelayFrame frame;
    frame.type = kRelayTypeIdent;
    const std::string body = build_ident_payload(ident);
    frame.payload.assign(body.begin(), body.end());
    const std::vector<uint8_t> wire = encode_relay_frame(frame);
    ws.send_frame(0x2, std::string(wire.begin(), wire.end()));
    const std::string resp = ws_relay_payload(ws);
    if (resp.empty()) return false;
    RelayFrame ack;
    if (!decode_relay_frame(reinterpret_cast<const uint8_t*>(resp.data()),
                            resp.size(), ack)) {
        return false;
    }
    return ack.type == kRelayTypeIdent && parse_ident_ack_payload(
        std::string(ack.payload.begin(), ack.payload.end()));
}

std::uint64_t status_counter(const HttpRpcOutcome& r, const char* key) {
    if (!r.ok || !r.result.contains(key)) return 0;
    return r.result[key].get<std::uint64_t>();
}

}  // namespace

TEST(SwarmRelayLoopback, EndToEndExchangeAndStatusCounters) {
    SwarmRendezvousHarness h(RelayHarnessConfigMaker::make(std::chrono::seconds(120)));
    ASSERT_TRUE(h.ok());
    SwarmTestNode a, b;
    auto reg_a = register_node_two_steps(h.port(), a, reg_nonce(), "relay-tok");
    ASSERT_TRUE(reg_a.ok) << "register a: " << reg_a.error_message;
    auto reg_b = register_node_two_steps(h.port(), b, reg_nonce(), "relay-tok");
    ASSERT_TRUE(reg_b.ok) << "register b: " << reg_b.error_message;

    RelaySink sa, sb;
    SwarmRelayClient ca(client_config(a, h.port(), "relay-tok"));
    SwarmRelayClient cb(client_config(b, h.port(), "relay-tok"));
    ca.set_message_handler([&sa](const std::string& s, const std::string& p) {
        sa.on_message(s, p);
    });
    ca.set_closed_handler([&sa](const std::string& s, const std::string& r) {
        sa.on_closed(s, r);
    });
    cb.set_message_handler([&sb](const std::string& s, const std::string& p) {
        sb.on_message(s, p);
    });
    cb.set_closed_handler([&sb](const std::string& s, const std::string& r) {
        sb.on_closed(s, r);
    });
    cb.set_accept_policy([&a](const SwarmRelayClient::OfferInfo& o) {
        return o.from == a.node_id();  // 接受端只认预期对端发起的会话
    });
    ASSERT_TRUE(ca.start());
    ASSERT_TRUE(cb.start());

    // 会话：A → B
    const std::string sid = ca.open_session(b.node_id());
    ASSERT_FALSE(sid.empty());
    // 等接受端激活（OPENED ack 到达）
    ASSERT_TRUE(wait_until([&] { return cb.session_direction(sid) != 0; }));

    // 密钥一致 + 方向标签对齐（同一 DH，两端 HKDF 必同钥）
    const std::vector<uint8_t> ka = ca.session_key(sid);
    const std::vector<uint8_t> kb = cb.session_key(sid);
    ASSERT_EQ(ka.size(), 32u);
    EXPECT_EQ(ka, kb);
    EXPECT_EQ(ca.session_direction(sid),
              kRelayDirInitiatorToAcceptor);
    EXPECT_EQ(cb.session_direction(sid), kRelayDirAcceptorToInitiator);

    // 双向密文交换（服务器只见密文——零知识在 e2e 内存扫描里钉）
    ASSERT_TRUE(ca.send(sid, "ping-from-a"));
    ASSERT_TRUE(sb.wait_message("ping-from-a"));
    ASSERT_TRUE(cb.send(sid, "pong-from-b"));
    ASSERT_TRUE(sa.wait_message("pong-from-b"));

    // relayStatus 计数面（§6）
    auto st = test::http_rpc_call(h.port(), kRelayMethodStatus, nlohmann::json::object(), 1,
                                  "relay-tok");
    ASSERT_TRUE(st.ok) << "relayStatus: " << st.error_message;
    EXPECT_EQ(st.result["active"].get<int>(), 1);
    EXPECT_EQ(status_counter(st, "total_opened"), 1u);
    EXPECT_EQ(status_counter(st, "bytes_a2b"),
              static_cast<std::uint64_t>(std::string("ping-from-a").size() + 16));
    EXPECT_EQ(status_counter(st, "bytes_b2a"),
              static_cast<std::uint64_t>(std::string("pong-from-b").size() + 16));
    ASSERT_TRUE(st.result["sessions"].is_array());
    ASSERT_EQ(st.result["sessions"].size(), 1u);
    EXPECT_EQ(st.result["sessions"][0]["sid"].get<std::string>(), sid);
    EXPECT_EQ(st.result["sessions"][0]["state"].get<std::string>(), "active");

    // 显式关闭：发起端本地摘表无回执（close_session 语义），对端收
    // closed("closed")
    ca.close_session(sid);
    ASSERT_TRUE(wait_until([&] { return sb.closed_reason(sid) == "closed"; }));
    EXPECT_EQ(sa.closed_reason(sid), std::string());  // 发起端不回执
    st = test::http_rpc_call(h.port(), kRelayMethodStatus, nlohmann::json::object(), 2, "relay-tok");
    ASSERT_TRUE(st.ok);
    EXPECT_EQ(st.result["active"].get<int>(), 0);
    EXPECT_EQ(status_counter(st, "total_closed"), 1u);

    ca.stop();
    cb.stop();
}

TEST(SwarmRelayLoopback, UnsignedIdentAndTamperedOpenRejected) {
    SwarmRendezvousHarness h(RelayHarnessConfigMaker::make(std::chrono::seconds(120)));
    ASSERT_TRUE(h.ok());
    SwarmTestNode a, b;
    auto reg_a = register_node_two_steps(h.port(), a, reg_nonce(), "relay-tok");
    ASSERT_TRUE(reg_a.ok) << "register a: " << reg_a.error_message;
    auto reg_b = register_node_two_steps(h.port(), b, reg_nonce(), "relay-tok");
    ASSERT_TRUE(reg_b.ok) << "register b: " << reg_b.error_message;

    auto st0 = test::http_rpc_call(h.port(), kRelayMethodStatus,
                                   nlohmann::json::object(), 1, "relay-tok");
    ASSERT_TRUE(st0.ok) << "relayStatus: " << st0.error_message;
    const std::uint64_t rejects0 = status_counter(st0, "auth_rejections");

    // 未签名（签名乱但形状合规）IDENT → CLOSE{sid:"", reason:"rejected"}
    {
        SwarmWsClient ws;
        ASSERT_TRUE(ws.connect(h.port(), "relay-tok", nullptr, "/v1/relay"));
        RelayIdentPayload ident;
        ident.node_id = a.node_id();
        ident.pubkey = a.pubkey_hex();
        ident.nonce = make_challenge_value();
        ident.sig = std::string(128, 'a');  // 形状合规的伪签名
        RelayFrame frame;
        frame.type = kRelayTypeIdent;
        const std::string body = build_ident_payload(ident);
        frame.payload.assign(body.begin(), body.end());
        const std::vector<uint8_t> wire = encode_relay_frame(frame);
        ws.send_frame(0x2, std::string(wire.begin(), wire.end()));
        const std::string resp = ws_relay_payload(ws);
        ASSERT_FALSE(resp.empty());
        RelayFrame close_frame;
        ASSERT_TRUE(decode_relay_frame(
            reinterpret_cast<const uint8_t*>(resp.data()), resp.size(),
            close_frame));
        EXPECT_EQ(close_frame.type, kRelayTypeClose);
        EXPECT_TRUE(close_frame.sid.empty());
        const auto cp = parse_close_payload(
            std::string(close_frame.payload.begin(), close_frame.payload.end()));
        ASSERT_TRUE(cp.has_value());
        EXPECT_EQ(cp->reason, std::string(kRelayCloseReasonRejected));
    }

    // 合法 IDENT 后，eph_pub 签后篡改的 OPEN → CLOSE{sid:""}（验签拒）
    {
        SwarmWsClient ws;
        ASSERT_TRUE(ws.connect(h.port(), "relay-tok", nullptr, "/v1/relay"));
        ASSERT_TRUE(raw_ident(ws, b));

        RelayOpenPayload open;
        open.to = a.node_id();
        open.eph_pub = hex_of(32, 0xE1);  // 64 hex chars
        open.nonce = make_challenge_value();
        open.sig = SwarmCrypto::sign(
            b.seed(),
            signing_payload(kRelayMethodOpen, open.nonce,
                            open_signing_params(open)));
        ASSERT_FALSE(open.sig.empty());
        // 签后偷换临时公钥（密钥面篡改——sig 覆盖面钉死）
        RelayOpenPayload tampered = open;
        tampered.eph_pub = hex_of(32, 0xE2);
        RelayFrame frame;
        frame.type = kRelayTypeOpen;
        const std::string body = build_open_payload(tampered);
        frame.payload.assign(body.begin(), body.end());
        const std::vector<uint8_t> wire = encode_relay_frame(frame);
        ws.send_frame(0x2, std::string(wire.begin(), wire.end()));
        const std::string resp = ws_relay_payload(ws);
        ASSERT_FALSE(resp.empty());
        RelayFrame close_frame;
        ASSERT_TRUE(decode_relay_frame(
            reinterpret_cast<const uint8_t*>(resp.data()), resp.size(),
            close_frame));
        EXPECT_EQ(close_frame.type, kRelayTypeClose);
        EXPECT_TRUE(close_frame.sid.empty());
    }

    // TEXT 帧被忽略（relay 面纯二进制；不影响后续业务帧）
    {
        SwarmWsClient ws;
        ASSERT_TRUE(ws.connect(h.port(), "relay-tok", nullptr, "/v1/relay"));
        ws.send_text("hello-text");
        EXPECT_TRUE(raw_ident(ws, b));
    }

    auto st = test::http_rpc_call(h.port(), kRelayMethodStatus, nlohmann::json::object(), 2,
                                  "relay-tok");
    ASSERT_TRUE(st.ok) << "relayStatus: " << st.error_message;
    // 至少 3 次拒收：伪签名 IDENT + 篡改 OPEN + （TEXT 用例不产生拒收）
    EXPECT_GE(status_counter(st, "auth_rejections"), rejects0 + 2);
}

TEST(SwarmRelayLoopback, IntruderDataAndWrongKeyRejected) {
    SwarmRendezvousHarness h(RelayHarnessConfigMaker::make(std::chrono::seconds(120)));
    ASSERT_TRUE(h.ok());
    SwarmTestNode a, b, intruder;
    auto reg_a = register_node_two_steps(h.port(), a, reg_nonce(), "relay-tok");
    ASSERT_TRUE(reg_a.ok) << "register a: " << reg_a.error_message;
    auto reg_b = register_node_two_steps(h.port(), b, reg_nonce(), "relay-tok");
    ASSERT_TRUE(reg_b.ok) << "register b: " << reg_b.error_message;
    ASSERT_TRUE(
        register_node_two_steps(h.port(), intruder, reg_nonce(), "relay-tok").ok);

    RelaySink sb;
    SwarmTestNode w;
    auto reg_w = register_node_two_steps(h.port(), w, reg_nonce(), "relay-tok");
    ASSERT_TRUE(reg_w.ok) << "register w: " << reg_w.error_message;
    SwarmRelayClient ca(client_config(a, h.port(), "relay-tok"));
    SwarmRelayClient cb(client_config(b, h.port(), "relay-tok"));
    cb.set_message_handler([&sb](const std::string& s, const std::string& p) {
        sb.on_message(s, p);
    });
    cb.set_closed_handler([&sb](const std::string& s, const std::string& r) {
        sb.on_closed(s, r);
    });
    cb.set_accept_policy([&a, &w](const SwarmRelayClient::OfferInfo& o) {
        // a-b 正常会话 + w-b 错钥剧本会话都放行（对端白名单）
        return o.from == a.node_id() || o.from == w.node_id();
    });
    ASSERT_TRUE(ca.start());
    ASSERT_TRUE(cb.start());
    const std::string sid = ca.open_session(b.node_id());
    ASSERT_FALSE(sid.empty());
    ASSERT_TRUE(wait_until([&] { return cb.session_direction(sid) != 0; }));

    // 局外人（合法 IDENT、非成员）发 DATA：会话表成员门拒，计数涨
    auto st0 = test::http_rpc_call(h.port(), kRelayMethodStatus,
                                   nlohmann::json::object(), 1, "relay-tok");
    ASSERT_TRUE(st0.ok) << "relayStatus: " << st0.error_message;
    const std::uint64_t rejects0 = status_counter(st0, "auth_rejections");
    {
        SwarmWsClient ws;
        ASSERT_TRUE(ws.connect(h.port(), "relay-tok", nullptr, "/v1/relay"));
        ASSERT_TRUE(raw_ident(ws, intruder));
        RelayFrame frame;
        frame.type = kRelayTypeData;
        frame.sid = sid;  // 真实 sid，但局外人不在成员表
        frame.payload.assign(48, 0x42);
        const std::vector<uint8_t> wire = encode_relay_frame(frame);
        ws.send_frame(0x2, std::string(wire.begin(), wire.end()));
        // 拒收是无声的（只计数）；给服务器处理窗口后直接收口
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    auto st1 = test::http_rpc_call(h.port(), kRelayMethodStatus,
                                   nlohmann::json::object(), 2, "relay-tok");
    ASSERT_TRUE(st1.ok) << "relayStatus: " << st1.error_message;
    EXPECT_EQ(status_counter(st1, "auth_rejections"), rejects0 + 1);
    // 会话不受影响：正常消息仍通
    ASSERT_TRUE(ca.send(sid, "still-alive"));
    ASSERT_TRUE(sb.wait_message("still-alive"));

    // 错密钥 DATA：会话 W(裸 WS，独立身份)→B(真 client)。成员身份才可
    // 注帧（上一段已证局外人进不了转发），W 以发起端身份绑一条裸连接，
    // 用错 AES 钥封帧——接受端真 client AEAD 开封失败 → 本地拆会话 +
    // CLOSE badframe（验收②「密钥错误被拒」的接收端半边）
    std::string wsid;
    {
        SwarmWsClient ws;
        ASSERT_TRUE(ws.connect(h.port(), "relay-tok", nullptr, "/v1/relay"));
        ASSERT_TRUE(raw_ident(ws, w));
        // OPEN →（B 真 client ACCEPT）→ OPENED 全量帧里取 sid
        RelayOpenPayload open;
        open.to = b.node_id();
        open.eph_pub = hex_of(32, 0xE3);
        open.nonce = make_challenge_value();
        open.sig = SwarmCrypto::sign(
            w.seed(), signing_payload(kRelayMethodOpen, open.nonce,
                                      open_signing_params(open)));
        RelayFrame open_frame;
        open_frame.type = kRelayTypeOpen;
        const std::string open_body = build_open_payload(open);
        open_frame.payload.assign(open_body.begin(), open_body.end());
        const std::vector<uint8_t> open_wire = encode_relay_frame(open_frame);
        ws.send_frame(0x2, std::string(open_wire.begin(), open_wire.end()));

        std::string opened_resp;
        ASSERT_TRUE(wait_until([&] {
            const std::string r = ws_relay_payload(ws);
            if (r.empty()) return false;
            RelayFrame f;
            if (!decode_relay_frame(reinterpret_cast<const uint8_t*>(r.data()),
                                    r.size(), f)) {
                return false;
            }
            if (f.type != kRelayTypeOpened) return false;
            opened_resp = r;
            return true;
        }, 5000));
        RelayFrame opened_frame;
        ASSERT_TRUE(decode_relay_frame(
            reinterpret_cast<const uint8_t*>(opened_resp.data()),
            opened_resp.size(), opened_frame));
        const auto op = parse_opened_payload(std::string(
            opened_frame.payload.begin(), opened_frame.payload.end()));
        ASSERT_TRUE(op.has_value());
        wsid = op->sid;
        ASSERT_FALSE(wsid.empty());
        // B 侧已激活
        ASSERT_TRUE(wait_until([&] { return cb.session_direction(wsid) != 0; }));

        // 错钥密文（成员 W 发出 → 服务器照转 → B 开封失败）
        std::vector<uint8_t> wrong_key(32, 0x00);
        const std::vector<uint8_t> sealed = SwarmCrypto::aes256gcm_seal(
            wrong_key, relay_frame_nonce(kRelayDirInitiatorToAcceptor, 0),
            std::vector<uint8_t>(8, 0x11));
        RelayFrame frame;
        frame.type = kRelayTypeData;
        frame.sid = wsid;
        frame.payload = sealed;
        const std::vector<uint8_t> wire = encode_relay_frame(frame);
        ws.send_frame(0x2, std::string(wire.begin(), wire.end()));
        // B 拆会话 CLOSE{sid, badframe} → 服务器派发回 W
        const std::string resp = ws_relay_payload(ws, 5000);
        ASSERT_FALSE(resp.empty());
        RelayFrame close_frame;
        ASSERT_TRUE(decode_relay_frame(
            reinterpret_cast<const uint8_t*>(resp.data()), resp.size(),
            close_frame));
        EXPECT_EQ(close_frame.type, kRelayTypeClose);
        EXPECT_EQ(close_frame.sid, wsid);
        const auto cp = parse_close_payload(std::string(
            close_frame.payload.begin(), close_frame.payload.end()));
        ASSERT_TRUE(cp.has_value());
        EXPECT_EQ(cp->reason, std::string(kRelayCloseReasonBadframe));
    }
    // 接受端本地完整性拆除上抛 "decrypt"
    ASSERT_TRUE(wait_until([&] { return sb.closed_reason(wsid) == "decrypt"; }));

    ca.stop();
    cb.stop();
}

TEST(SwarmRelayLoopback, OpenToOfflineTargetFails) {
    SwarmRendezvousHarness h(RelayHarnessConfigMaker::make(std::chrono::seconds(120)));
    ASSERT_TRUE(h.ok());
    SwarmTestNode a, gone;
    auto reg_a = register_node_two_steps(h.port(), a, reg_nonce(), "relay-tok");
    ASSERT_TRUE(reg_a.ok) << "register a: " << reg_a.error_message;
    auto reg_gone = register_node_two_steps(h.port(), gone, reg_nonce(), "relay-tok");
    ASSERT_TRUE(reg_gone.ok) << "register gone: " << reg_gone.error_message;

    SwarmRelayClient ca(client_config(a, h.port(), "relay-tok"));
    ASSERT_TRUE(ca.start());
    // 目标注册过但从未持 IDENT 绑定的 relay 连接 → kTargetOffline → CLOSE""
    const std::string sid = ca.open_session(gone.node_id());
    EXPECT_TRUE(sid.empty());
    ca.stop();
}

TEST(SwarmRelayLoopback, IdleSweepReclaimsSession) {
    SwarmRendezvousHarness h(RelayHarnessConfigMaker::make(std::chrono::seconds(1)));
    ASSERT_TRUE(h.ok());
    SwarmTestNode a, b;
    auto reg_a = register_node_two_steps(h.port(), a, reg_nonce(), "relay-tok");
    ASSERT_TRUE(reg_a.ok) << "register a: " << reg_a.error_message;
    auto reg_b = register_node_two_steps(h.port(), b, reg_nonce(), "relay-tok");
    ASSERT_TRUE(reg_b.ok) << "register b: " << reg_b.error_message;

    RelaySink sa, sb;
    SwarmRelayClient ca(client_config(a, h.port(), "relay-tok"));
    SwarmRelayClient cb(client_config(b, h.port(), "relay-tok"));
    ca.set_closed_handler([&sa](const std::string& s, const std::string& r) {
        sa.on_closed(s, r);
    });
    cb.set_closed_handler([&sb](const std::string& s, const std::string& r) {
        sb.on_closed(s, r);
    });
    cb.set_accept_policy([&a](const SwarmRelayClient::OfferInfo& o) {
        return o.from == a.node_id();  // 接受端只认预期对端发起的会话
    });
    ASSERT_TRUE(ca.start());
    ASSERT_TRUE(cb.start());
    const std::string sid = ca.open_session(b.node_id());
    ASSERT_FALSE(sid.empty());
    ASSERT_TRUE(wait_until([&] { return cb.session_direction(sid) != 0; }));

    // 无数据流 → 服务器 idle 清扫 → 双端 CLOSE "idle"
    ASSERT_TRUE(wait_until([&] { return sa.closed_reason(sid) == "idle"; }, 5000));
    ASSERT_TRUE(wait_until([&] { return sb.closed_reason(sid) == "idle"; }, 2000));
    auto st = test::http_rpc_call(h.port(), kRelayMethodStatus,
                                   nlohmann::json::object(), 3, "relay-tok");
    ASSERT_TRUE(st.ok) << "relayStatus: " << st.error_message;
    EXPECT_GE(status_counter(st, "idle_reclaims"), 1u);
    EXPECT_EQ(st.result["active"].get<int>(), 0);

    ca.stop();
    cb.stop();
}

TEST(SwarmRelayLoopback, RateLimitTeardown) {
    SwarmRendezvousHarness h(RelayHarnessConfigMaker::make(std::chrono::seconds(120), 2));
    ASSERT_TRUE(h.ok());
    SwarmTestNode a, b;
    auto reg_a = register_node_two_steps(h.port(), a, reg_nonce(), "relay-tok");
    ASSERT_TRUE(reg_a.ok) << "register a: " << reg_a.error_message;
    auto reg_b = register_node_two_steps(h.port(), b, reg_nonce(), "relay-tok");
    ASSERT_TRUE(reg_b.ok) << "register b: " << reg_b.error_message;

    RelaySink sa, sb;
    SwarmRelayClient ca(client_config(a, h.port(), "relay-tok"));
    SwarmRelayClient cb(client_config(b, h.port(), "relay-tok"));
    ca.set_closed_handler([&sa](const std::string& s, const std::string& r) {
        sa.on_closed(s, r);
    });
    cb.set_closed_handler([&sb](const std::string& s, const std::string& r) {
        sb.on_closed(s, r);
    });
    cb.set_accept_policy([&a](const SwarmRelayClient::OfferInfo& o) {
        return o.from == a.node_id();  // 接受端只认预期对端发起的会话
    });
    ASSERT_TRUE(ca.start());
    ASSERT_TRUE(cb.start());
    const std::string sid = ca.open_session(b.node_id());
    ASSERT_FALSE(sid.empty());
    ASSERT_TRUE(wait_until([&] { return cb.session_direction(sid) != 0; }));

    // 限速 2 帧/秒：第 3 帧触发限速拆除 → 双端 CLOSE "rejected"
    ASSERT_TRUE(ca.send(sid, "m1"));
    ASSERT_TRUE(ca.send(sid, "m2"));
    (void)ca.send(sid, "m3-over-rate");
    ASSERT_TRUE(wait_until([&] { return sa.closed_reason(sid) == "rejected"; },
                           3000));
    ASSERT_TRUE(wait_until([&] { return sb.closed_reason(sid) == "rejected"; },
                           2000));

    ca.stop();
    cb.stop();
}

TEST(SwarmRelayLoopback, RelayDisabledPathReturns404) {
    test::HarnessConfig cfg;  // relay_enabled 默认关
    SwarmRendezvousHarness h(cfg);
    ASSERT_TRUE(h.ok());
    SwarmWsClient ws;
    bool ok = true;
    ws.connect(h.port(), "", &ok, "/v1/relay");  // 非 101 返回 false，fd 留存
    EXPECT_FALSE(ok);
    EXPECT_NE(ws.handshake_raw().find("404"), std::string::npos);
}

TEST(SwarmRelayLoopback, RelayWsDeniedWithoutBearer) {
    SwarmRendezvousHarness h(RelayHarnessConfigMaker::make(std::chrono::seconds(120)));
    ASSERT_TRUE(h.ok());
    SwarmWsClient ws;
    bool ok = true;
    ws.connect(h.port(), "", &ok, "/v1/relay");  // 非 101 返回 false，fd 留存
    EXPECT_FALSE(ok);
    EXPECT_NE(ws.handshake_raw().find("401"), std::string::npos);
}

}  // namespace falcon::swarm
