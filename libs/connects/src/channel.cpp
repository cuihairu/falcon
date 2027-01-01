#include <falcon/connects/channel.hpp>

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

namespace falcon::connects {
namespace {

template <std::size_t N>
bool is_zero(const std::array<std::uint8_t, N>& bytes) {
    return std::all_of(bytes.begin(), bytes.end(),
                       [](std::uint8_t byte) { return byte == 0; });
}

}  // namespace

struct DeviceChannel::Link {
    Impl* endpoints[2] = {nullptr, nullptr};
    bool closed = false;
};

struct DeviceChannel::Impl {
    Impl(std::shared_ptr<Link> shared_link, std::size_t endpoint_index,
         DeviceChannelConfig channel_config)
        : link(std::move(shared_link)),
          index(endpoint_index),
          config(std::move(channel_config)) {}

    std::shared_ptr<Link> link;
    std::size_t index = 0;
    DeviceChannelConfig config;
    DataHandler data_handler;
    CloseHandler close_handler;
    bool callbacks_active = true;
};

DeviceChannelConfig make_channel_config(const DeviceIdentity& local_identity,
                                        const PairingResult& paired) {
    if (paired.peer_public_key == local_identity.public_key
        || is_zero(paired.peer_public_key)
        || is_zero(paired.session_key)) {
        return {};
    }
    DeviceChannelConfig config;
    config.local_public_key = local_identity.public_key;
    config.peer_public_key = paired.peer_public_key;
    config.session_key = paired.session_key;
    return config;
}

DeviceChannel::DeviceChannel(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

DeviceChannel::~DeviceChannel() {
    close();
}

DeviceChannel::DeviceChannel(DeviceChannel&&) noexcept = default;

DeviceChannel& DeviceChannel::operator=(DeviceChannel&& other) noexcept {
    if (this != &other) {
        // Defaulted move-assignment would free the old Impl without closing
        // its link, leaving the peer endpoint with a dangling pointer.
        try {
            close();
        } catch (...) {
            // Move-assignment is noexcept; a throwing close handler must not
            // turn into terminate.
        }
        impl_ = std::move(other.impl_);
    }
    return *this;
}

void DeviceChannel::set_data_handler(DataHandler handler) {
    if (!impl_ || !impl_->link || impl_->link->closed
        || !impl_->callbacks_active) {
        return;
    }
    impl_->data_handler = std::move(handler);
}

void DeviceChannel::set_close_handler(CloseHandler handler) {
    if (!impl_ || !impl_->link || impl_->link->closed
        || !impl_->callbacks_active) {
        return;
    }
    impl_->close_handler = std::move(handler);
}

bool DeviceChannel::send(const std::vector<std::uint8_t>& payload) {
    if (!impl_ || !impl_->link || impl_->link->closed) return false;
    auto* peer = impl_->link->endpoints[1 - impl_->index];
    if (!peer || !peer->callbacks_active) return false;

    // 取出 per-endpoint 副本：handler 内若触发 close，也不会让本次调用崩溃。
    auto handler = peer->data_handler;
    if (!handler) return true;  // 无订阅者不视为投递失败
    handler(payload);
    return true;
}

bool DeviceChannel::close() {
    if (!impl_ || !impl_->link || impl_->link->closed) return false;
    const auto link = impl_->link;
    link->closed = true;

    std::vector<CloseHandler> handlers;
    handlers.reserve(2);
    for (auto* endpoint : link->endpoints) {
        if (!endpoint) continue;
        endpoint->callbacks_active = false;
        if (endpoint->close_handler) handlers.push_back(endpoint->close_handler);
        endpoint->data_handler = nullptr;
        endpoint->close_handler = nullptr;
    }
    for (auto& handler : handlers) handler();
    return true;
}

bool DeviceChannel::is_open() const {
    return impl_ && impl_->link && !impl_->link->closed;
}

ChannelState DeviceChannel::state() const {
    return is_open() ? ChannelState::kOpen : ChannelState::kClosed;
}

const std::array<std::uint8_t, kIdentityKeyBytes>&
DeviceChannel::peer_public_key() const {
    static const std::array<std::uint8_t, kIdentityKeyBytes> empty{};
    return impl_ ? impl_->config.peer_public_key : empty;
}

const DeviceChannelConfig& DeviceChannel::config() const {
    static const DeviceChannelConfig empty{};
    return impl_ ? impl_->config : empty;
}

std::pair<std::unique_ptr<DeviceChannel>, std::unique_ptr<DeviceChannel>>
make_loopback_channel_pair(const DeviceChannelConfig& local,
                           const DeviceChannelConfig& remote) {
    if (local.local_public_key != remote.peer_public_key
        || remote.local_public_key != local.peer_public_key
        || local.session_key != remote.session_key) {
        return {nullptr, nullptr};
    }
    if (is_zero(local.local_public_key) || is_zero(local.peer_public_key)
        || is_zero(local.session_key)) {
        return {nullptr, nullptr};
    }

    auto link = std::make_shared<DeviceChannel::Link>();
    auto first = std::unique_ptr<DeviceChannel>(new DeviceChannel(
        std::make_unique<DeviceChannel::Impl>(link, 0, local)));
    auto second = std::unique_ptr<DeviceChannel>(new DeviceChannel(
        std::make_unique<DeviceChannel::Impl>(link, 1, remote)));
    link->endpoints[0] = first->impl_.get();
    link->endpoints[1] = second->impl_.get();
    return {std::move(first), std::move(second)};
}

}  // namespace falcon::connects
