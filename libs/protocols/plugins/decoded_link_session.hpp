#pragma once

#include <falcon/exceptions.hpp>
#include <falcon/protocol_registry.hpp>

#include <functional>
#include <memory>
#include <stdexcept>
#include <string>

namespace falcon::protocols::detail {

class DecodedLinkTransferSession final : public TransferSession {
public:
    DecodedLinkTransferSession(TransferSessionParameters parameters,
                               std::unique_ptr<TransferSession> delegate)
        : parameters_(std::move(parameters)), delegate_(std::move(delegate)) {}

    const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    Capabilities capabilities() const noexcept override {
        return delegate_->capabilities();
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override {
        delegate_->run(events, writes, cancelled);
    }

private:
    TransferSessionParameters parameters_;
    std::unique_ptr<TransferSession> delegate_;
};

inline std::unique_ptr<TransferSession> create_decoded_link_session(
    const TransferSessionParameters& parameters, ProtocolRegistry* registry,
    const std::function<std::string(const std::string&)>& decode) {
    if (!registry) {
        throw UnsupportedProtocolException(
            "decoded-link registry is unavailable");
    }
    auto decoded = decode(parameters.url);
    auto* handler = registry->get_handler_for_url(decoded);
    auto* provider = handler ? dynamic_cast<ITransferSessionProvider*>(handler) : nullptr;
    if (!provider) {
        throw UnsupportedProtocolException(
            "decoded-link target has no TransferSession provider");
    }

    auto delegated_parameters = parameters;
    delegated_parameters.url = std::move(decoded);
    auto session = provider->create_session(delegated_parameters);
    if (!session) {
        throw UnsupportedProtocolException(
            "decoded-link target declined TransferSession execution");
    }
    return std::make_unique<DecodedLinkTransferSession>(parameters,
                                                        std::move(session));
}

}  // namespace falcon::protocols::detail
