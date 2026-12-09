/**
 * @file device_controller.hpp
 * @brief 设备面（§3.3 M2）：绑定请求（设备端无鉴权）→ 已登录会话确认
 *        → 设备入列 → challenge/attest 免密码设备身份认证（Ed25519，
 *        §3.3 表）；解绑即失权（state='revoked'，attest 403 落点，
 *        ACC-SRV-006 的 daemon 门消费此判定）。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <drogon/HttpController.h>

#include <functional>

namespace falcon::accountd {

class DeviceController
    : public drogon::HttpController<DeviceController, /*AutoCreation=*/true>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(DeviceController::bind_request, "/api/v1/devices/bind-requests",
                  drogon::Post);
    ADD_METHOD_TO(DeviceController::list_devices, "/api/v1/devices",
                  drogon::Get);
    ADD_METHOD_TO(DeviceController::confirm_device,
                  "/api/v1/devices/{id}/confirm", drogon::Post);
    ADD_METHOD_TO(DeviceController::unbind_device, "/api/v1/devices/{id}",
                  drogon::Delete);
    ADD_METHOD_TO(DeviceController::challenge, "/api/v1/devices/challenge",
                  drogon::Post);
    ADD_METHOD_TO(DeviceController::attest, "/api/v1/devices/attest",
                  drogon::Post);
    ADD_METHOD_TO(DeviceController::lookup, "/api/v1/devices/lookup",
                  drogon::Post);
    METHOD_LIST_END

    // 设备端（无鉴权）：提交绑定申请；同指纹重复 pending 幂等返回原请求
    void bind_request(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);

    // （鉴权）设备列 + 本账号 pending 确认列表
    void list_devices(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);

    // （鉴权，必须来自已登录会话）确认绑定：pending → bound
    void confirm_device(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::int64_t id);

    // （鉴权）解绑：state='revoked'，即时失权
    void unbind_device(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::int64_t id);

    // 设备端：取挑战 nonce（单次有效，TTL）
    void challenge(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);

    // 设备端：Ed25519 签 sha256(nonce) 证明持私钥；非 bound 一律 403
    void attest(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);

    // 服务间（X-Falcon-Service-Token）：按指纹查归属——daemon 强身份门的
    // bound 判定权威面（ACC-SRV-006）。attest 的 challenge 按指纹单条、
    // 一次消费，daemon 不能借它判定，见 account-service.md §3.3
    void lookup(
        const drogon::HttpRequestPtr& req,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback);
};

} // namespace falcon::accountd
