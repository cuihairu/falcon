#include <falcon/connects/nat.hpp>

#include <utility>
#include <vector>

namespace falcon::connects {
namespace {

ProbeResult probe_or_assume(const std::function<ProbeResult()>& probe,
                            const char* assumed_reason) {
    if (!probe) return ProbeResult{true, assumed_reason};
    return probe();
}

DeliveryResult failure(const std::string& reason) {
    return DeliveryResult{false, TransportKind::kNone, reason};
}

}  // namespace

NatFallbackConnector::NatFallbackConnector(TransportEndpoint direct,
                                           TransportEndpoint relay)
    : direct_(std::move(direct)), relay_(std::move(relay)) {}

DeliveryResult NatFallbackConnector::send_once(
    const std::vector<std::uint8_t>& payload) {
    const auto direct_probe = probe_or_assume(
        direct_.probe, "no direct probe installed; assuming reachable");
    if (direct_probe.available) {
        if (!direct_.send) {
            return failure("direct route selected but no sender installed");
        }
        if (direct_.send(payload)) {
            return DeliveryResult{true, TransportKind::kDirect,
                                  "delivered over direct route: "
                                      + direct_probe.reason};
        }
        // 直连 send 已经接触过传输层，改走中继可能重复送达，因此不回退。
        return failure("direct send failed; relay not attempted to avoid "
                       "duplicate delivery");
    }

    const auto relay_probe = probe_or_assume(
        relay_.probe, "no relay probe installed; assuming reachable");
    if (!relay_probe.available) {
        return failure("direct unreachable (" + direct_probe.reason
                       + "); relay unavailable (" + relay_probe.reason + ")");
    }
    if (!relay_.send) {
        return failure("relay route selected but no sender installed");
    }
    if (relay_.send(payload)) {
        return DeliveryResult{true, TransportKind::kRelay,
                              "delivered over relay after direct failure"};
    }
    return failure("relay send failed");
}

}  // namespace falcon::connects
