/**
 * @file protocol_registry.cpp
 * @brief Protocol registry implementation
 * @author Falcon Team
 * @date 2026-04-22
 */

#include <falcon/protocol_registry.hpp>
#include <falcon/exceptions.hpp>
#include <algorithm>
#include <shared_mutex>
#include <stdexcept>

namespace falcon {
namespace {

class TransferProtocolAdapter final : public IProtocolHandler,
                                      public ITransferSessionProvider {
public:
    explicit TransferProtocolAdapter(std::unique_ptr<ITransferProtocol> protocol)
        : protocol_(std::move(protocol)) {}

    std::string protocol_name() const override { return protocol_->protocol_name(); }
    std::vector<std::string> supported_schemes() const override {
        return protocol_->supported_schemes();
    }
    bool can_handle(const std::string& url) const override {
        return protocol_->can_handle(url);
    }
    FileInfo get_file_info(const std::string& url,
                           const DownloadOptions& options) override {
        return protocol_->get_file_info(url, options);
    }
    void download(DownloadTask::Ptr, IEventListener*) override {
        throw std::logic_error("session-native protocol cannot use legacy download entry");
    }
    void pause(DownloadTask::Ptr) override {}
    void resume(DownloadTask::Ptr, IEventListener*) override {}
    void cancel(DownloadTask::Ptr) override {}
    std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override {
        auto session = protocol_->create_session(parameters);
        if (!session) {
            throw UnsupportedProtocolException(
                "session-native protocol declined the transfer mode");
        }
        return session;
    }

private:
    std::unique_ptr<ITransferProtocol> protocol_;
};

}  // namespace

ProtocolRegistry::ProtocolRegistry() = default;

ProtocolRegistry::~ProtocolRegistry() = default;

void ProtocolRegistry::register_handler(std::unique_ptr<IProtocolHandler> handler) {
    if (!handler) {
        return;
    }

    const std::string protocol = handler->protocol_name();

    // Check if handler for this protocol already exists
    std::unique_lock<std::shared_mutex> lock(mutex_);
    auto it = handlers_.find(protocol);
    if (it != handlers_.end()) {
        // Replace existing handler
        handlers_.erase(it);
    }

    handlers_[protocol] = std::move(handler);
}

void ProtocolRegistry::register_protocol(
    std::unique_ptr<ITransferProtocol> protocol) {
    if (!protocol) return;
    register_handler(std::make_unique<TransferProtocolAdapter>(std::move(protocol)));
}

IProtocolHandler* ProtocolRegistry::find_handler_unlocked(const std::string& protocol) const {
    auto it = handlers_.find(protocol);
    if (it != handlers_.end()) {
        return it->second.get();
    }
    return nullptr;
}

IProtocolHandler* ProtocolRegistry::get_handler(const std::string& protocol) const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return find_handler_unlocked(protocol);
}

IProtocolHandler* ProtocolRegistry::get_handler_for_url(
    const std::string& url, const std::string& protocol_hint) const {
    // An explicit sniffer hint wins over URL inference. It is intentionally
    // limited to HLS: an extensionless mpegurl must still reach the HLS
    // handler instead of falling through to the generic HTTP handler.
    const bool hint_hls = protocol_hint == "hls" || protocol_hint == "m3u8";
    const bool hint_dash = protocol_hint == "dash" || protocol_hint == "mpd";
    if (hint_hls || hint_dash) {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        auto* handler = find_handler_unlocked(hint_dash ? "dash" : "hls");
        if (handler) return handler;
    }

    // First, try to extract scheme from URL
    const size_t scheme_end = url.find("://");
    if (scheme_end != std::string::npos) {
        std::string scheme = url.substr(0, scheme_end);

        // Handle special cases
        if (scheme == "http" || scheme == "https") {
            // Check for Metalink files (before generic http routing)
            if (url.find(".meta4") != std::string::npos ||
                url.find(".metalink") != std::string::npos) {
                std::shared_lock<std::shared_mutex> lock(mutex_);
                auto* metalink_handler = find_handler_unlocked("metalink");
                if (metalink_handler && metalink_handler->can_handle(url)) {
                    return metalink_handler;
                }
            }
            // Check for HLS/DASH manifests before generic HTTP routing.
            if (url.find(".m3u8") != std::string::npos) {
                std::shared_lock<std::shared_mutex> lock(mutex_);
                auto* hls_handler = find_handler_unlocked("hls");
                if (hls_handler && hls_handler->can_handle(url)) {
                    return hls_handler;
                }
            }
            if (url.find(".mpd") != std::string::npos) {
                std::shared_lock<std::shared_mutex> lock(mutex_);
                auto* dash_handler = find_handler_unlocked("dash");
                if (dash_handler && dash_handler->can_handle(url)) {
                    return dash_handler;
                }
            }
        }

        {
            std::shared_lock<std::shared_mutex> lock(mutex_);
            auto* handler = find_handler_unlocked(scheme);
            if (handler) {
                return handler;
            }
        }
    }

    // If scheme-based lookup fails, try all handlers
    std::shared_lock<std::shared_mutex> lock(mutex_);
    for (const auto& pair : handlers_) {
        if (pair.second->can_handle(url)) {
            return pair.second.get();
        }
    }

    return nullptr;
}

std::vector<std::string> ProtocolRegistry::supported_protocols() const {
    std::vector<std::string> protocols;

    {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        protocols.reserve(handlers_.size());
        for (const auto& pair : handlers_) {
            protocols.push_back(pair.first);
        }
    }

    std::sort(protocols.begin(), protocols.end());
    return protocols;
}

std::vector<std::string> ProtocolRegistry::supported_schemes() const {
    std::vector<std::string> schemes;

    {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        for (const auto& pair : handlers_) {
            auto handler_schemes = pair.second->supported_schemes();
            schemes.insert(schemes.end(),
                          handler_schemes.begin(),
                          handler_schemes.end());
        }
    }

    // Sort and deduplicate
    std::sort(schemes.begin(), schemes.end());
    schemes.erase(std::unique(schemes.begin(), schemes.end()),
                  schemes.end());

    return schemes;
}

bool ProtocolRegistry::supports_url(const std::string& url) const {
    return get_handler_for_url(url) != nullptr;
}

size_t ProtocolRegistry::handler_count() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return handlers_.size();
}

} // namespace falcon
