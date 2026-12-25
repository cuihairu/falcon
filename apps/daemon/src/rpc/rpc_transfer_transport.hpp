#pragma once

/**
 * @file rpc_transfer_transport.hpp
 * @brief 设备传送的 RPC 帧泵传输（todo UI-D2D-001 临时传输面）
 *
 * DDC-002b 设备通道（libdatachannel DTLS）落地前的过渡传输：把
 * TransferService 的 TransferTransport 缝接到「对端 daemon RPC」上——
 * 出站帧 POST 为 falcon.transferFrame（hex 帧 + 发送侧自报基址），
 * 入站 POST（json_rpc_server 分派）经 accept_inbound 投回
 * TransferService::enqueue_inbound。
 *
 * 路由（帧不携带身份，DDC-005b 设计；通道层负责对端绑定）：
 *  - 出站：TransferService::set_submit_observer 路由缝登记
 *    transfer id → 对端设备台账 endpoint（配对期双方互相学到的基址，
 *    UI-D2D-001 临时寻址）；receive 侧回帧路由 = accept_inbound 听到
 *    该 id 时的发送侧自报基址。
 *  - 无路由的出站帧直接丢弃：引擎看门狗把该传送判 failed——比猜一个
 *    地址更诚实。
 *
 * 鉴权边界（过渡期如实记录）：falcon.transferFrame 走既有 token 闸
 * （未配 secret 的 daemon 本就全开放；配了 secret 则对端需知道本端
 * token 才能投帧——临时限制，DDC-002b 提供认证通道后消除）。
 *
 * 线程安全：send 由引擎 worker 调用、accept_inbound 由 RPC 线程调用，
 * 路由表一把互斥；帧泵 POST 在锁外。
 *
 * @author Falcon Team
 * @date 2026-12-04
 */

#include <nlohmann/json.hpp>

#include "rpc/transfer_service.hpp"

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace falcon::daemon::rpc {

class RpcTransferTransport {
public:
    struct Deps {
        /// 本端对外基址（随出站帧自报，对端借此登记回帧路由）
        std::string self_endpoint;
        /// 设备 id → 对端 RPC 基址（台账查找；未配对/无基址返回空串）
        std::function<std::string(const std::string& device_id)>
            resolve_endpoint;
        /// 入站帧汇（= TransferService::enqueue_inbound）
        std::function<void(const std::vector<std::uint8_t>&)> inbound_sink;
        /// 帧泵缝（测试注入回环假泵；生产 = JsonRpcClient POST
        /// falcon.transferFrame，main 接线）。返回显式 result/error outcome
        std::function<RpcDispatchOutcome(const std::string& endpoint,
                                         const std::string& frame_hex,
                                         const std::string& self_endpoint)>
            post_frame;
    };

    explicit RpcTransferTransport(Deps deps);

    /// 传输缝视图（TransferService::bind_transport 目标）
    TransferTransport& transport() { return transport_; }

    /// TransferService::set_submit_observer 的登记口（UI-D2D-001 路由缝）
    void observe_submit(const std::string& id, const std::string& device_id);

    /// 入站帧（json_rpc_server falcon.transferFrame 分派）：登记回帧
    /// 路由（transfer id → 发送侧自报基址）后投入站汇。帧形状非法返回
    /// false（分派层回 -32602）。verified_device_id 非空时（LAN-002，
    /// 强身份门验签通过）路由按已验身份绑定：回帧寻址只信台账解析，
    /// 自报基址不再作为寻址依据。
    bool accept_inbound(const std::string& sender_endpoint,
                        const std::vector<std::uint8_t>& frame,
                        const std::string& verified_device_id = {});

    /// 测试缝：该 transfer id 的出站路由是否已登记
    bool has_route(const std::string& id) const;

private:
    /// true = 帧已交给对端 RPC（result 形状）；false = 无路由/无泵/对端回 error
    bool send_frame(const std::vector<std::uint8_t>& frame);

    struct Route {
        std::string endpoint;    ///< 对端基址（submit 侧台账或入站自报）
        std::string device_id;   ///< 已验设备身份（verified=true 时寻址键）
        bool verified = false;   ///< true = 回帧只信台账解析，不信自报基址
    };

    Deps deps_;
    TransferTransport transport_;
    mutable std::mutex mutex_;
    std::map<std::string, Route> routes_;  ///< transfer id → 出站路由
};

} // namespace falcon::daemon::rpc
