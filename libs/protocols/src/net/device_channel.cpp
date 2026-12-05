/**
 * @file device_channel.cpp
 * @brief 设备间加密数据通道会话实现——正文见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "falcon/protocols/net/device_channel.hpp"

#include <rtc/candidate.hpp>
#include <rtc/configuration.hpp>
#include <rtc/datachannel.hpp>
#include <rtc/description.hpp>
#include <rtc/peerconnection.hpp>

#include <cctype>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>
#include <variant>

namespace falcon::net {
namespace {

using SteadyClock = std::chrono::steady_clock;

int remaining_ms(SteadyClock::time_point deadline)
{
    const auto now = SteadyClock::now();
    if (now >= deadline) {
        return 0;
    }
    return static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
            .count());
}

} // namespace

std::string normalize_fingerprint(const std::string& fingerprint)
{
    std::string out;
    out.reserve(fingerprint.size());
    for (char c : fingerprint) {
        if (c == ':' || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            continue;
        }
        out.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

std::string fingerprint_from_sdp(const std::string& sdp)
{
    const std::string needle = "a=fingerprint:";
    const std::size_t pos = sdp.find(needle);
    if (pos == std::string::npos) {
        return {};
    }
    const std::size_t begin = pos + needle.size();
    std::size_t end = sdp.find('\n', begin);
    if (end == std::string::npos) {
        end = sdp.size();
    }
    std::string line = sdp.substr(begin, end - begin);
    // 跳过算法名 token（"sha-256 <hex>"；算法由 DTLS 握手协商，登记面
    // 只对 hex 本身）
    const std::size_t space = line.find(' ');
    if (space != std::string::npos) {
        line = line.substr(space + 1);
    }
    return normalize_fingerprint(line);
}

bool fingerprint_matches(const std::string& attested, const std::string& actual)
{
    if (attested.empty() || actual.empty()) {
        return false;
    }
    return normalize_fingerprint(attested) == normalize_fingerprint(actual);
}

struct DeviceChannelSession::Impl {
    explicit Impl(DeviceChannelConfig cfg) : config(std::move(cfg)) {}

    DeviceChannelConfig config;
    bool initiator = false;
    std::mutex mutex;
    std::condition_variable cv;

    enum class Phase { kIdle, kConnecting, kOpen, kFailed, kClosed };
    Phase phase = Phase::kIdle;
    ChannelFailure failure = ChannelFailure::kNone;
    bool fingerprint_ok = true;
    std::deque<std::string> inbox;

    std::shared_ptr<rtc::PeerConnection> pc;
    std::shared_ptr<rtc::DataChannel> dc;
    ISignalingChannel* signaling = nullptr;
    /// 先于对端描述到达的候选缓冲（addRemoteCandidate 在 remote
    /// description 缺位时直接抛 logic_error——按到达序缓存，描述一落位
    /// 立即回灌）
    std::deque<std::string> pending_candidates;
    /// 已设过的远端描述（libdatachannel 描述回调可能重复触发，重复
    /// setRemoteDescription 会扰动协商）
    std::string last_remote_sdp;

    void fail_locked(ChannelFailure why)
    {
        if (phase == Phase::kFailed || phase == Phase::kClosed) {
            return;
        }
        failure = why;
        phase = Phase::kFailed;
        // 只关 datachannel 不关 PeerConnection：pc->close() 会同步回调
        // onStateChange → handle_state 重入本锁（std::mutex 非递归即死
        // 锁）；pc 的关闭统一收敛到 teardown（析构面，无锁持有）
        if (dc) {
            dc->close();
        }
        cv.notify_all();
    }

    /// 通道挂接（initiator 建的 / responder 收的同一处理）
    void attach_channel(std::shared_ptr<rtc::DataChannel> channel)
    {
        std::lock_guard<std::mutex> lock(mutex);
        dc = channel;
        dc->onOpen([this] { handle_channel_open(); });
        dc->onMessage([this](rtc::message_variant data) {
            handle_message(std::move(data));
        });
        if (dc->isOpen()) {
            handle_channel_open_locked();
        }
        cv.notify_all();
    }

    void handle_channel_open()
    {
        // 自取锁：既在持有 mutex 的 attach 路径外被 rtc 回调线程调用，
        // 也被 attach_channel 持锁路径调用——故拆出无锁核 + 外壳
        std::lock_guard<std::mutex> lock(mutex);
        handle_channel_open_locked();
    }

    void handle_channel_open_locked()
    {
        if (phase == Phase::kFailed || phase == Phase::kClosed) {
            return;
        }
        if (!fingerprint_ok) {
            return;  // 指纹判死后通道不得转开
        }
        phase = Phase::kOpen;
        cv.notify_all();
    }

    /// 连接即核指纹（DTLS 已保证证书↔SDP 指纹；这里钉 SDP 指纹↔登记值）
    void verify_fingerprint_locked()
    {
        if (config.expected_peer_fingerprint.empty()) {
            return;  // 未登记 = 不做身份钉死（仅加密；模块级场景）
        }
        fingerprint_ok = false;
        const auto remote = pc->remoteDescription();
        if (!remote) {
            return;
        }
        const auto fp = remote->fingerprint();
        if (!fp || fp->value.empty()) {
            return;
        }
        if (fingerprint_matches(config.expected_peer_fingerprint, fp->value)) {
            fingerprint_ok = true;
        } else {
            fail_locked(ChannelFailure::kFingerprintMismatch);
        }
    }

    void handle_state(rtc::PeerConnection::State state)
    {
        std::lock_guard<std::mutex> lock(mutex);
        switch (state) {
        case rtc::PeerConnection::State::Connected:
            verify_fingerprint_locked();
            cv.notify_all();
            break;
        case rtc::PeerConnection::State::Failed:
            fail_locked(phase == Phase::kOpen ? ChannelFailure::kClosed
                                              : ChannelFailure::kTimeout);
            break;
        case rtc::PeerConnection::State::Closed:
            fail_locked(ChannelFailure::kClosed);
            break;
        default:
            break;
        }
    }

    void handle_message(rtc::message_variant data)
    {
        // 只有 kOpen 后的帧才入箱：指纹判死/已关会话的迟到帧一律丢弃
        // （业务帧不得越过认证闸）
        if (phase != Phase::kOpen) {
            return;
        }
        if (std::holds_alternative<rtc::string>(data)) {
            inbox.push_back(std::string(std::get<rtc::string>(data)));
        } else {
            const auto& bytes = std::get<rtc::binary>(data);
            inbox.emplace_back(reinterpret_cast<const char*>(bytes.data()),
                               bytes.size());
        }
        cv.notify_all();
    }

    /// 析构序（libdatachannel 回调线程存活期）：先关 PeerConnection 停
    /// 握手/收包，再关并释放 datachannel，最后清回调——逆序会在 rtc
    /// 线程上 use-after-free
    void teardown()
    {
        if (pc) {
            pc->close();
        }
        if (dc) {
            dc->resetCallbacks();
            dc->close();
            dc.reset();
        }
        if (pc) {
            pc->resetCallbacks();
            pc.reset();
        }
    }
};

DeviceChannelSession::DeviceChannelSession(bool initiator,
                                           DeviceChannelConfig config)
    : impl_(new Impl(std::move(config)))
{
    impl_->initiator = initiator;
    rtc::Configuration rtc_cfg;  // 无 iceServers：host/打洞预开路径候选
    impl_->pc = std::make_shared<rtc::PeerConnection>(rtc_cfg);

    Impl* impl = impl_.get();
    impl->pc->onStateChange([impl](rtc::PeerConnection::State state) {
        impl->handle_state(state);
    });
    impl->pc->onLocalDescription([impl](rtc::Description description) {
        // 信令缝约定 post 非阻塞：允许在 rtc 回调线程直发
        if (impl->signaling) {
            impl->signaling->post_description(std::string(description));
        }
    });
    impl->pc->onLocalCandidate([impl](rtc::Candidate candidate) {
        if (impl->signaling) {
            impl->signaling->post_candidate(std::string(candidate));
        }
    });
    if (!initiator) {
        impl->pc->onDataChannel([impl](std::shared_ptr<rtc::DataChannel> dc) {
            impl->attach_channel(std::move(dc));
        });
    }
}

DeviceChannelSession::~DeviceChannelSession()
{
    impl_->teardown();  // impl_ 由 unique_ptr 释放（回调已清空，先于成员析构）
}

bool DeviceChannelSession::open(ISignalingChannel& signaling)
{
    Impl* impl = impl_.get();
    const auto deadline =
        SteadyClock::now()
        + std::chrono::milliseconds(impl->config.connect_timeout_ms);

    {
        std::lock_guard<std::mutex> lock(impl->mutex);
        if (impl->phase != Impl::Phase::kIdle) {
            return false;  // 会话一次性：open 只许一次
        }
        impl->phase = Impl::Phase::kConnecting;
    }

    // 信令先挂（initiator 建通道即触发自动协商，onLocalDescription 可能
    // 立即携 offer 回调——offer 不得发进未就绪的信令缝）；responder 不
    // 建通道，等 setRemoteDescription(offer) 自动生成 answer
    impl->signaling = &signaling;
    if (impl->initiator) {
        // 本端通道：createDataChannel 的返回值即要挂接的通道（等价于
        // responder 侧 onDataChannel 交付的那枚）；返回即触发自动协商
        impl->attach_channel(impl->pc->createDataChannel("falcon1"));
    }

    // 统一双端循环：描述与候选按到达序处理（候选先于描述到达时缓存，
    // 描述落位即回灌）；initiator 收 answer、responder 收 offer，谁都
    // 不依赖对方先走
    while (true) {
        {
            std::lock_guard<std::mutex> lock(impl->mutex);
            if (impl->phase == Impl::Phase::kOpen
                    || impl->phase == Impl::Phase::kFailed
                    || impl->phase == Impl::Phase::kClosed) {
                break;
            }
        }
        const int left = remaining_ms(deadline);
        if (left <= 0) {
            std::lock_guard<std::mutex> lock(impl->mutex);
            impl->fail_locked(ChannelFailure::kTimeout);
            break;
        }
        // 短片等待：phase 转开/转败发生在 rtc 回调线程（onOpen/onDataChannel
        // 与信令消息无关时也会发生），长阻塞在信令缝里会错过它直到超时
        const SignalingMessage msg = signaling.wait(std::min(left, 50));
        {
            std::lock_guard<std::mutex> lock(impl->mutex);
            if (impl->phase == Impl::Phase::kFailed
                    || impl->phase == Impl::Phase::kClosed) {
                break;
            }
        }
        if (msg.empty()) {
            continue;  // 本片无消息：回环顶重查 phase/时限（缝静默≠缝死）
        }
        try {
            if (!msg.sdp.empty()) {
                std::lock_guard<std::mutex> lock(impl->mutex);
                if (msg.sdp == impl->last_remote_sdp) {
                    continue;  // 重复描述（描述回调重触发）不再扰动协商
                }
                impl->last_remote_sdp = msg.sdp;
            }
            if (!msg.candidate.empty()) {
                std::lock_guard<std::mutex> lock(impl->mutex);
                if (!impl->pc->remoteDescription()) {
                    impl->pending_candidates.push_back(msg.candidate);
                    continue;
                }
            }
            if (!msg.sdp.empty()) {
                impl->pc->setRemoteDescription(rtc::Description(msg.sdp));
                // 描述落位：回灌缓冲中的早到候选
                std::deque<std::string> drain;
                {
                    std::lock_guard<std::mutex> lock(impl->mutex);
                    drain.swap(impl->pending_candidates);
                }
                for (const std::string& line : drain) {
                    impl->pc->addRemoteCandidate(rtc::Candidate(line));
                }
            } else if (!msg.candidate.empty()) {
                impl->pc->addRemoteCandidate(rtc::Candidate(msg.candidate));
            }
        } catch (const std::exception&) {
            std::lock_guard<std::mutex> lock(impl->mutex);
            impl->fail_locked(ChannelFailure::kExchangeFailed);
            break;
        }
    }

    // 通道开等齐（onOpen/onDataChannel 回调转 kOpen；指纹判死/对端关走
    // 失败分支）
    std::unique_lock<std::mutex> lock(impl->mutex);
    impl->cv.wait_until(lock, deadline, [impl] {
        return impl->phase == Impl::Phase::kOpen
               || impl->phase == Impl::Phase::kFailed
               || impl->phase == Impl::Phase::kClosed;
    });
    if (impl->phase == Impl::Phase::kOpen) {
        return true;
    }
    if (impl->phase == Impl::Phase::kIdle
            || impl->phase == Impl::Phase::kConnecting) {
        impl->fail_locked(ChannelFailure::kTimeout);
    }
    return false;
}

bool DeviceChannelSession::send(const std::string& payload)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->phase != Impl::Phase::kOpen || !impl_->dc) {
        return false;
    }
    return impl_->dc->send(payload);
}

bool DeviceChannelSession::wait_message(std::string& payload)
{
    Impl* impl = impl_.get();
    const auto deadline =
        SteadyClock::now()
        + std::chrono::milliseconds(impl->config.message_timeout_ms);
    std::unique_lock<std::mutex> lock(impl->mutex);
    impl->cv.wait_until(lock, deadline, [impl] {
        return !impl->inbox.empty()
               || impl->phase == Impl::Phase::kFailed
               || impl->phase == Impl::Phase::kClosed;
    });
    if (impl->inbox.empty()) {
        return false;  // 超时或已关；错误码读 error()
    }
    payload = std::move(impl->inbox.front());
    impl->inbox.pop_front();
    return true;
}

std::string DeviceChannelSession::local_fingerprint() const
{
    if (!impl_->pc) {
        return {};
    }
    const auto local = impl_->pc->localDescription();
    if (!local) {
        return {};
    }
    const auto fp = local->fingerprint();
    return fp ? normalize_fingerprint(fp->value) : std::string();
}

bool DeviceChannelSession::is_open() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->phase == Impl::Phase::kOpen;
}

ChannelFailure DeviceChannelSession::error() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->failure;
}

} // namespace falcon::net
