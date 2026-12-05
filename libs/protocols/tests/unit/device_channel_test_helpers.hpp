/// 设备通道测试共械（DDC-002b 与 DDC-007c 集成腿共用）：进程内信令
/// 交汇点 + 链路信令适配 + 回环打洞先行。仅测试编（LibDataChannel 门内）。
#ifndef FALCON_TESTS_DEVICE_CHANNEL_TEST_HELPERS_HPP
#define FALCON_TESTS_DEVICE_CHANNEL_TEST_HELPERS_HPP

#include <falcon/protocols/net/device_channel.hpp>
#include <falcon/protocols/net/peer_punch.hpp>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dc_test {

/// 进程内信令交汇：两枚端点各自 post 对方、wait 取对方（生产=受认证
/// 信令缝 DDC-003a；此处内存面）。每条描述留档供指纹核对。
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

/// 交汇点挂钩 ISignalingChannel 的单端视图（self：自己在交汇点的端点号）
class LinkedSignaling : public falcon::net::ISignalingChannel {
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
inline bool punch_loopback_first(const char* tag)
{
    auto hooks_a = falcon::net::make_udp_hooks("127.0.0.1", 0);
    auto hooks_b = falcon::net::make_udp_hooks("127.0.0.1", 0);
    if (!hooks_a || !hooks_b) {
        return false;
    }
    falcon::net::PunchConfig config;
    config.max_rounds = 5;
    config.probes_per_candidate = 2;
    config.round_interval_ms = 20;
    config.total_timeout_ms = 2000;

    falcon::net::PunchSession session_a(config, std::move(hooks_a), tag);
    falcon::net::PunchSession session_b(config, std::move(hooks_b), tag);

    falcon::net::PunchResult result_b;
    std::thread thread_b(
        [&] { result_b = session_b.punch({session_a.local_endpoint()}); });
    const falcon::net::PunchResult result_a =
        session_a.punch({session_b.local_endpoint()});
    thread_b.join();
    return result_a.outcome == falcon::net::PunchOutcome::kDirect
           && result_b.outcome == falcon::net::PunchOutcome::kDirect;
}

}  // namespace dc_test

#endif  // FALCON_TESTS_DEVICE_CHANNEL_TEST_HELPERS_HPP
