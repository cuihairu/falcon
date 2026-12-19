/**
 * @file channel.hpp
 * @brief 设备通道与直接连接（DLC-074）
 *
 * 通道把 DLC-073 配对产物绑定为一对端点：双方会话密钥一致、彼此公钥匹配
 * 才能建链。当前实现提供进程内回环直连，用于验证载荷字节一致与关闭语义；
 * 传输层只负责把 send() 的字节投递到对端 data handler，不引入下载引擎、
 * 账号或 Qt。真实网络传输由后续 DLC-075 接入。
 *
 * 任一端 close() 都会关闭整条链路：两端 data/close handler 立即摘除，
 * 后续 send() 返回 false，不再产生任何读写回调；close handler 每端最多一次。
 */

#pragma once

#include <falcon/connects/identity.hpp>
#include <falcon/connects/pairing.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace falcon::connects {

enum class ChannelState {
    kOpen = 0,
    kClosed,
};

struct DeviceChannelConfig {
    std::array<std::uint8_t, kIdentityKeyBytes> local_public_key{};
    std::array<std::uint8_t, kIdentityKeyBytes> peer_public_key{};
    std::array<std::uint8_t, kPairingSessionKeyBytes> session_key{};
};

/// 由本地身份与配对结果生成绑定配置；自配对结果返回空配置。
DeviceChannelConfig make_channel_config(
    const DeviceIdentity& local_identity, const PairingResult& paired);

/**
 * @brief 单端设备通道。非线程安全：同一通道的 send/close/handler 设置
 * 应由单一执行序列串行调用。
 */
class DeviceChannel {
public:
    using DataHandler = std::function<void(const std::vector<std::uint8_t>&)>;
    using CloseHandler = std::function<void()>;

    ~DeviceChannel();

    DeviceChannel(const DeviceChannel&) = delete;
    DeviceChannel& operator=(const DeviceChannel&) = delete;
    DeviceChannel(DeviceChannel&&) noexcept;
    DeviceChannel& operator=(DeviceChannel&&) noexcept;

    void set_data_handler(DataHandler handler);
    void set_close_handler(CloseHandler handler);

    /// 向对端投递字节；链路关闭后返回 false 且不触发任何回调。
    bool send(const std::vector<std::uint8_t>& payload);

    /// 关闭整条链路；首次关闭触发两端 close handler，重复关闭返回 false。
    bool close();

    bool is_open() const;
    ChannelState state() const;

    const std::array<std::uint8_t, kIdentityKeyBytes>& peer_public_key() const;
    const DeviceChannelConfig& config() const;

private:
    struct Impl;
    struct Link;

    explicit DeviceChannel(std::unique_ptr<Impl> impl);

    friend std::pair<std::unique_ptr<DeviceChannel>, std::unique_ptr<DeviceChannel>>
    make_loopback_channel_pair(const DeviceChannelConfig& local,
                               const DeviceChannelConfig& remote);

    std::unique_ptr<Impl> impl_;
};

/**
 * @brief 建立两端回环直连。配置必须互相绑定（A.local == B.peer、
 * B.local == A.peer、会话密钥一致）；不匹配返回两个空指针。
 */
std::pair<std::unique_ptr<DeviceChannel>, std::unique_ptr<DeviceChannel>>
make_loopback_channel_pair(const DeviceChannelConfig& local,
                           const DeviceChannelConfig& remote);

}  // namespace falcon::connects
