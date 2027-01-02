/**
 * @file protocol_registry.cpp
 * @brief Protocol registry implementation
 * @author Falcon Team
 * @date 2026-04-22
 */

#include <falcon/protocol_registry.hpp>
#include <falcon/exceptions.hpp>
#include <cctype>
#include <algorithm>
#include <shared_mutex>
#include <stdexcept>

namespace falcon {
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
    // DLC-104j: register directly by metadata and session factory instead of legacy IProtocolHandler table.
    auto keep = std::shared_ptr<ITransferProtocol>(std::move(protocol));
    NativeProtocolRegistration entry;
    entry.protocol_name = keep->protocol_name();
    entry.supported_schemes = keep->supported_schemes();
    entry.can_handle = [keep](const std::string& url) {
        return keep->can_handle(url);
    };
    entry.create_session = [keep](const TransferSessionParameters& params) {
        return keep->create_session(params);
    };
    register_session_factory(std::move(entry));
}

namespace {

bool contains_scheme(const std::vector<std::string>& schemes,
                     const std::string& target) {
    for (const auto& s : schemes) {
        if (s == target) return true;
    }
    return false;
}

std::string lower_scheme_of(const std::string& url) {
    const auto pos = url.find("://");
    if (pos == std::string::npos) return {};
    std::string scheme = url.substr(0, pos);
    for (auto& ch : scheme) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return scheme;
}

} // namespace

void ProtocolRegistry::register_session_factory(
    NativeProtocolRegistration registration) {
    if (registration.protocol_name.empty() || !registration.create_session) {
        return;
    }
    std::unique_lock<std::shared_mutex> lock(mutex_);
    for (auto& existing : native_entries_) {
        if (existing->protocol_name == registration.protocol_name) {
            existing = std::make_shared<NativeProtocolRegistration>(
                std::move(registration));
            return;
        }
    }
    native_entries_.push_back(std::make_shared<NativeProtocolRegistration>(
        std::move(registration)));
}

std::shared_ptr<NativeProtocolRegistration>
ProtocolRegistry::find_native_entry_unlocked(
    const std::string& url, const std::string& protocol_hint) const {
    auto matches = [](const std::shared_ptr<NativeProtocolRegistration>& e,
                      const std::string& u) {
        return e->can_handle ? e->can_handle(u) : true;
    };
    auto find_named = [&](const std::string& name)
        -> std::shared_ptr<NativeProtocolRegistration> {
        for (const auto& e : native_entries_) {
            if (e->protocol_name == name && matches(e, url)) return e;
        }
        return nullptr;
    };

    if (protocol_hint == "hls" || protocol_hint == "m3u8") {
        if (auto e = find_named("hls")) return e;
    } else if (protocol_hint == "dash" || protocol_hint == "mpd") {
        if (auto e = find_named("dash")) return e;
    }

    const std::string scheme = lower_scheme_of(url);
    if (!scheme.empty()) {
        if (scheme == "http" || scheme == "https") {
            if (url.find(".meta4") != std::string::npos ||
                url.find(".metalink") != std::string::npos) {
                if (auto e = find_named("metalink")) return e;
            }
            if (url.find(".m3u8") != std::string::npos) {
                if (auto e = find_named("hls")) return e;
            }
            if (url.find(".mpd") != std::string::npos) {
                if (auto e = find_named("dash")) return e;
            }
        }
        for (const auto& e : native_entries_) {
            if (e->protocol_name == scheme) return e;
        }
        for (const auto& e : native_entries_) {
            if (contains_scheme(e->supported_schemes, scheme)) return e;
        }
    }
    for (const auto& e : native_entries_) {
        if (matches(e, url)) return e;
    }
    return nullptr;
}

bool ProtocolRegistry::has_native_protocol_for_url(
    const std::string& url, const std::string& protocol_hint) const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return find_native_entry_unlocked(url, protocol_hint) != nullptr;
}

std::unique_ptr<TransferSession> ProtocolRegistry::create_native_session(
    const std::string& url, const TransferSessionParameters& parameters,
    const std::string& protocol_hint) const {
    std::shared_ptr<NativeProtocolRegistration> entry;
    {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        entry = find_native_entry_unlocked(url, protocol_hint);
    }
    if (!entry) {
        throw UnsupportedProtocolException(
            "No native session factory for URL: " + url);
    }
    auto session = entry->create_session(parameters);
    if (!session) {
        throw UnsupportedProtocolException(
            "Native session factory declined URL: " + url);
    }
    return session;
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
        protocols.reserve(handlers_.size() + native_entries_.size());
        for (const auto& pair : handlers_) {
            protocols.push_back(pair.first);
        }
        for (const auto& e : native_entries_) {
            if (handlers_.find(e->protocol_name) == handlers_.end()) {
                protocols.push_back(e->protocol_name);
            }
        }
    }

    std::sort(protocols.begin(), protocols.end());
    return protocols;
}  // GCOVR_EXCL_LINE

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
        for (const auto& e : native_entries_) {
            schemes.insert(schemes.end(), e->supported_schemes.begin(),
                          e->supported_schemes.end());
        }
    }

    // Sort and deduplicate
    std::sort(schemes.begin(), schemes.end());
    schemes.erase(std::unique(schemes.begin(), schemes.end()),
                  schemes.end());

    return schemes;
}  // GCOVR_EXCL_LINE

bool ProtocolRegistry::supports_url(const std::string& url) const {
    if (get_handler_for_url(url) != nullptr) return true;
    return has_native_protocol_for_url(url);
}

size_t ProtocolRegistry::handler_count() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    size_t count = handlers_.size();
    for (const auto& e : native_entries_) {
        if (handlers_.find(e->protocol_name) == handlers_.end()) ++count;
    }
    return count;
}

} // namespace falcon
