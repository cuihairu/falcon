#include "rpc/rpc_transfer_transport.hpp"

namespace falcon::daemon::rpc {
namespace {

std::string to_hex(const std::vector<std::uint8_t>& data) {
    static const char* kDigits = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (std::uint8_t b : data) {
        out.push_back(kDigits[b >> 4]);
        out.push_back(kDigits[b & 0x0f]);
    }
    return out;
}

} // namespace

RpcTransferTransport::RpcTransferTransport(Deps deps)
    : deps_(std::move(deps)) {
    transport_.send = [this](const std::vector<std::uint8_t>& frame) {
        send_frame(frame);
    };
    transport_.deliver = [this](const std::vector<std::uint8_t>& frame) {
        // 缝兼容入口（回环/测试接线）：无发送侧基址上下文，只投汇
        if (deps_.inbound_sink) deps_.inbound_sink(frame);
    };
}

void RpcTransferTransport::observe_submit(const std::string& id,
                                          const std::string& device_id) {
    if (!deps_.resolve_endpoint) return;
    const std::string endpoint = deps_.resolve_endpoint(device_id);
    std::lock_guard<std::mutex> lock(mutex_);
    routes_[id] = endpoint;
}

bool RpcTransferTransport::accept_inbound(
    const std::string& sender_endpoint,
    const std::vector<std::uint8_t>& frame) {
    std::uint8_t type = 0;
    nlohmann::json body;
    std::vector<std::uint8_t> payload;
    if (!parse_transfer_frame(frame, type, body, payload)) return false;
    if (body.is_object() && body.contains("id") && body["id"].is_string()) {
        std::lock_guard<std::mutex> lock(mutex_);
        routes_[body["id"].get<std::string>()] = sender_endpoint;
    }
    if (deps_.inbound_sink) deps_.inbound_sink(frame);
    return true;
}

bool RpcTransferTransport::has_route(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return routes_.count(id) > 0;
}

void RpcTransferTransport::send_frame(
    const std::vector<std::uint8_t>& frame) {
    // 引擎 worker 线程：解析拿 transfer id 查路由（锁内只查表），帧泵
    // POST 在锁外；无路由/形状非法 = 丢弃，看门狗按等帧超时收口
    std::uint8_t type = 0;
    nlohmann::json body;
    std::vector<std::uint8_t> payload;
    if (!parse_transfer_frame(frame, type, body, payload)) return;
    if (!body.is_object() || !body.contains("id") || !body["id"].is_string()) {
        return;
    }
    std::string endpoint;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = routes_.find(body["id"].get<std::string>());
        if (it == routes_.end()) return;
        endpoint = it->second;
    }
    if (endpoint.empty() || !deps_.post_frame) return;
    deps_.post_frame(endpoint, to_hex(frame), deps_.self_endpoint);
}

} // namespace falcon::daemon::rpc
