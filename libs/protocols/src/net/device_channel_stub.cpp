/**
 * @file device_channel_stub.cpp
 * @brief 设备间加密数据通道缺席垫层——LibDataChannel 不可用时出库
 *
 * DDC-002b 的「优雅缺席」面：device_channel.cpp 仅在
 * LibDataChannel::LibDataChannel target 在位时入库（CMake 门），而
 * group_channel 等模块无条件引用 DeviceChannelSession 符号——缺库配置
 * 若无本垫层，.so 带未定义引用、消费方（falcon-cli 等）链接失败。
 * 垫层保持接口符号在位，行为面全部失败：open() 超时收口、
 * send()/wait_message() 恒 false，消费方照「通道不在位」降级走
 * 中继/轮询路径，与库缺席的语义一致。
 *
 * @author Falcon Team
 * @date 2026-12-06
 */

#include "falcon/protocols/net/device_channel.hpp"

namespace falcon::net {

/// 垫层无状态：Impl 空壳仅满足 pimpl 的构造/析构符号
struct DeviceChannelSession::Impl {
};

DeviceChannelSession::DeviceChannelSession(bool /*initiator*/,
                                           DeviceChannelConfig /*config*/)
    : impl_(std::make_unique<Impl>())
{
}

DeviceChannelSession::~DeviceChannelSession() = default;

bool DeviceChannelSession::open(ISignalingChannel& /*signaling*/)
{
    // 库缺席 = 通路永不收敛，按超时收口（消费方回退中继/轮询面）
    return false;
}

bool DeviceChannelSession::send(const std::string& /*payload*/)
{
    return false;
}

bool DeviceChannelSession::wait_message(std::string& /*payload*/)
{
    return false;
}

std::string DeviceChannelSession::local_fingerprint() const
{
    return {};
}

bool DeviceChannelSession::is_open() const
{
    return false;
}

ChannelFailure DeviceChannelSession::error() const
{
    return ChannelFailure::kTimeout;
}

} // namespace falcon::net
