//! Encrypted device channel (DDC-002b): after a successful loopback punch,
//! both ends establish an authenticated DTLS session over libdatachannel
//! and exchange test messages. Fingerprint pinning binds the negotiated
//! DTLS fingerprint to the value the pairing/signaling plane attests —
//! a mismatched attestation aborts the session even though DTLS itself
//! would succeed (that check is what turns "encrypted" into "authenticated").

#include <falcon/protocols/net/device_channel.hpp>
#include <falcon/protocols/net/peer_punch.hpp>

#include <cctype>
#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace {

using falcon::net::ChannelFailure;
using falcon::net::DeviceChannelConfig;
using falcon::net::DeviceChannelSession;
using falcon::net::ISignalingChannel;
using falcon::net::PunchConfig;
using falcon::net::PunchOutcome;
using falcon::net::PunchResult;
using falcon::net::PunchSession;

/// 进程内信令交汇：两枚端点各自 post 对方、wait 取对方（生产=已认证
/// 信令信道 DDC-003a；此处内存面）。每条描述留档供指纹核对。
class Rendezvous {
public:
    void post(int to, const falcon::net::SignalingMessage& msg)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queues_[to].push_back(msg);
        cv_.notify_all();
    }

    falcon::net::SignalingMessage wait(int from, int timeout_ms)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] {
            return !queues_[from].empty();
        });
        if (queues_[from].empty()) {
            return {};
        }
        falcon::net::SignalingMessage msg = std::move(queues_[from].front());
        queues_[from].pop_front();
        if (!msg.sdp.empty()) {
            seen_sdps_[from].push_back(msg.sdp);
        }
        return msg;
    }

    /// 端点 id 实际收到的全部 SDP 描述（信令面留档）
    std::vector<std::string> seen(int id)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return seen_sdps_[id];
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::map<int, std::deque<falcon::net::SignalingMessage>> queues_;
    std::map<int, std::vector<std::string>> seen_sdps_;
};

class LinkedSignaling : public ISignalingChannel {
public:
    LinkedSignaling(Rendezvous* rz, int self) : rz_(rz), self_(self) {}

    void post_description(const std::string& sdp) override
    {
        falcon::net::SignalingMessage msg;
        msg.sdp = sdp;
        rz_->post(1 - self_, msg);
    }
    void post_candidate(const std::string& candidate) override
    {
        falcon::net::SignalingMessage msg;
        msg.candidate = candidate;
        rz_->post(1 - self_, msg);
    }
    falcon::net::SignalingMessage wait(int timeout_ms) override
    {
        return rz_->wait(self_, timeout_ms);
    }

private:
    Rendezvous* rz_;
    int self_;
};

/// 回环打洞先行（「打洞成功后」的时序前提），成功返回 true
bool punch_loopback_first()
{
    auto hooks_a = falcon::net::make_udp_hooks("127.0.0.1", 0);
    auto hooks_b = falcon::net::make_udp_hooks("127.0.0.1", 0);
    if (!hooks_a || !hooks_b) {
        return false;
    }
    PunchConfig config;
    config.max_rounds = 5;
    config.probes_per_candidate = 2;
    config.round_interval_ms = 20;
    config.total_timeout_ms = 2000;

    PunchSession session_a(config, std::move(hooks_a), "chan-seq");
    PunchSession session_b(config, std::move(hooks_b), "chan-seq");

    PunchResult result_b;
    std::thread thread_b(
        [&] { result_b = session_b.punch({session_a.local_endpoint()}); });
    const PunchResult result_a = session_a.punch({session_b.local_endpoint()});
    thread_b.join();
    return result_a.outcome == PunchOutcome::kDirect
           && result_b.outcome == PunchOutcome::kDirect;
}

/// 验收主链：回环打洞成功 → 两端 DTLS 会话建立（指纹互见一致）→
/// 双向测试消息过通道
TEST(DeviceChannelTest, PunchThenChannelRoundTrip)
{
    ASSERT_TRUE(punch_loopback_first());

    Rendezvous rz;
    LinkedSignaling sig_a(&rz, 0);
    LinkedSignaling sig_b(&rz, 1);

    DeviceChannelConfig config;  // 模块级场景：无配对登记（不钉指纹）
    DeviceChannelSession alice(true, config);
    DeviceChannelSession bob(false, config);

    bool opened_a = false;
    std::thread thread_a([&] { opened_a = alice.open(sig_a); });
    const bool opened_b = bob.open(sig_b);
    thread_a.join();

    ASSERT_TRUE(opened_a) << static_cast<int>(alice.error());
    ASSERT_TRUE(opened_b) << static_cast<int>(bob.error());
    EXPECT_TRUE(alice.is_open());
    EXPECT_TRUE(bob.is_open());

    // 指纹互见一致：信令面上 A 的 SDP 指纹 == B 侧协商到的 A 指纹
    // （登记值核对属配对面职责，模块面钉「SDP 指纹↔登记值」一致性）
    for (const std::string& sdp : rz.seen(1)) {
        const std::string fp = falcon::net::fingerprint_from_sdp(sdp);
        if (!fp.empty()) {
            EXPECT_EQ(alice.local_fingerprint(), fp);
            break;
        }
    }
    EXPECT_FALSE(alice.local_fingerprint().empty());
    EXPECT_FALSE(bob.local_fingerprint().empty());
    EXPECT_NE(alice.local_fingerprint(), bob.local_fingerprint());

    // 双向测试消息（验收「交换测试消息」）
    EXPECT_TRUE(alice.send("ping-falcon"));
    std::string received;
    ASSERT_TRUE(bob.wait_message(received));
    EXPECT_EQ("ping-falcon", received);
    EXPECT_TRUE(bob.send("pong-falcon"));
    ASSERT_TRUE(alice.wait_message(received));
    EXPECT_EQ("pong-falcon", received);
}

/// 指纹钉死：登记值与协商值不一致 → 会话作废（kFingerprintMismatch），
/// 即使 DTLS 本身能握手成功——这一步才把「加密」升级成「已认证」
TEST(DeviceChannelTest, FingerprintMismatchAbortsEvenWhenDtlsWouldSucceed)
{
    Rendezvous rz;
    LinkedSignaling sig_a(&rz, 0);
    LinkedSignaling sig_b(&rz, 1);

    DeviceChannelConfig config;
    // 双端各持与对方真实证书不符的登记值（模拟配对记录被篡/接错登记面）
    config.expected_peer_fingerprint = "00:11:22:33:44:55:66:77:88:99:aa:bb:"
                                       "cc:dd:ee:ff:00:11:22:33:44:55:66:77:"
                                       "88:99:aa:bb:cc:dd:ee:ff";
    DeviceChannelSession alice(true, config);
    DeviceChannelSession bob(false, config);

    bool opened_a = false;
    std::thread thread_a([&] { opened_a = alice.open(sig_a); });
    const bool opened_b = bob.open(sig_b);
    thread_a.join();

    EXPECT_FALSE(opened_a);
    EXPECT_FALSE(opened_b);
    EXPECT_EQ(ChannelFailure::kFingerprintMismatch, alice.error());
    EXPECT_EQ(ChannelFailure::kFingerprintMismatch, bob.error());
    EXPECT_FALSE(alice.is_open());
    EXPECT_FALSE(bob.is_open());
    // 作废会话不收发：越闸的业务帧拒收
    EXPECT_FALSE(alice.send("should-not-flow"));
}

/// 对端不在线（信令缝静默）→ 有界失败，错误码 kTimeout（建连硬顶），
/// 不挂死、总时长被 connect_timeout_ms 硬顶
TEST(DeviceChannelTest, PeerOfflineFailsBounded)
{
    Rendezvous rz;
    LinkedSignaling sig_a(&rz, 0);  // 端点 1 永不上线：wait 超时回空串

    DeviceChannelConfig config;
    config.connect_timeout_ms = 500;
    DeviceChannelSession solo(true, config);

    const auto begin = std::chrono::steady_clock::now();
    EXPECT_FALSE(solo.open(sig_a));
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    const long ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    EXPECT_EQ(ChannelFailure::kTimeout, solo.error());
    EXPECT_GE(ms, 400);
    EXPECT_LE(ms, 3000);  // 有界：500ms 硬顶 + 调度松弛
    EXPECT_FALSE(solo.is_open());
    EXPECT_FALSE(solo.send("offline"));
}

/// 纯函数面：指纹归一化跨格式等值（冒号/大小写/空白），SDP 提取
TEST(DeviceChannelTest, FingerprintHelpersNormalizeAcrossFormats)
{
    // 两种形态都程序生成（不手抄长串：手抄必错一两位）
    std::string colon;
    std::string bare;
    for (int i = 0; i < 32; ++i) {
        const char hi = "0123456789ABCDEF"[i % 16];
        const char lo = "0123456789ABCDEF"[(i * 7 + 3) % 16];
        if (i > 0) {
            colon.push_back(':');
        }
        colon.push_back(hi);
        colon.push_back(lo);
        bare.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(hi))));
        bare.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(lo))));
    }
    EXPECT_EQ(falcon::net::normalize_fingerprint(colon), bare);
    EXPECT_EQ(64u, bare.size());
    EXPECT_FALSE(falcon::net::fingerprint_matches(colon, "zz"));
    EXPECT_TRUE(falcon::net::fingerprint_matches(colon, bare));

    const std::string sdp = "v=0\r\no=- 1 2 IN IP4 127.0.0.1\r\n"
                            "a=fingerprint:sha-256 AA:BB:CC\r\na=ice-ufrag:x\r\n";
    EXPECT_EQ("aabbcc", falcon::net::fingerprint_from_sdp(sdp));
    EXPECT_TRUE(falcon::net::fingerprint_matches(
        falcon::net::fingerprint_from_sdp(sdp), "Aa:Bb:CC"));
    EXPECT_TRUE(falcon::net::fingerprint_from_sdp("v=0 no fp").empty());
}

} // namespace
