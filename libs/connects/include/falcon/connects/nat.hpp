/**
 * @file nat.hpp
 * @brief NAT 探测与中继回退（DLC-075）
 *
 * 发送前先探测直连可达性：直连可用则只走直连，不再探测中继；直连不可达
 * 才探测并建立中继。payload 只投递一次——一旦选中某条传输并调用其 send，
 * 无论成败都不再向另一条传输重投，避免重复送达。本模块只做路线决策，
 * 具体传输字节由调用方注入（回环测试、后续真实网络或中继实现）。
 */

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace falcon::connects {

enum class TransportKind {
    kNone = 0,
    kDirect,
    kRelay,
};

struct ProbeResult {
    bool available = false;
    std::string reason;
};

struct TransportEndpoint {
    TransportKind kind = TransportKind::kNone;
    std::string address;
    std::function<ProbeResult()> probe;
    std::function<bool(const std::vector<std::uint8_t>&)> send;
};

struct DeliveryResult {
    bool delivered = false;
    TransportKind transport = TransportKind::kNone;
    std::string reason;
};

/**
 * @brief 直连优先、失败回退中继的路线选择器。非线程安全。
 */
class NatFallbackConnector {
public:
    NatFallbackConnector(TransportEndpoint direct, TransportEndpoint relay);

    DeliveryResult send_once(const std::vector<std::uint8_t>& payload);

private:
    TransportEndpoint direct_;
    TransportEndpoint relay_;
};

}  // namespace falcon::connects
