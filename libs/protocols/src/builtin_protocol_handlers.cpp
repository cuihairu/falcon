#include <falcon/protocols/builtin_handlers.hpp>
#include <falcon/exceptions.hpp>

#include <vector>

#if defined(FALCON_ENABLE_HTTP_PLUGIN) || defined(FALCON_ENABLE_HTTP)
#include "../plugins/http/http_handler.hpp"
#endif
#ifdef FALCON_ENABLE_FTP_PLUGIN
#include "../plugins/ftp/ftp_handler.hpp"
#endif
#ifdef FALCON_ENABLE_BT_PLUGIN
#include "../plugins/bittorrent/bittorrent_plugin.hpp"
#endif
#ifdef FALCON_ENABLE_SFTP_PLUGIN
#include "../plugins/sftp/sftp_handler.hpp"
#endif
#ifdef FALCON_ENABLE_WEBDAV_PLUGIN
#include "../plugins/webdav/webdav_handler.hpp"
#endif
#ifdef FALCON_ENABLE_ED2K_PLUGIN
#include "../plugins/ed2k/ed2k_plugin.hpp"
#endif
#ifdef FALCON_ENABLE_THUNDER_PLUGIN
#include "../plugins/thunder/thunder_plugin.hpp"
#endif
#ifdef FALCON_ENABLE_QQDL_PLUGIN
#include "../plugins/qqdl/qqdl_plugin.hpp"
#endif
#ifdef FALCON_ENABLE_FLASHGET_PLUGIN
#include "../plugins/flashget/flashget_plugin.hpp"
#endif
#ifdef FALCON_ENABLE_HLS_PLUGIN
#include "../plugins/hls/hls_plugin.hpp"
#endif
#ifdef FALCON_ENABLE_DASH_PLUGIN
#include "../plugins/dash/dash_plugin.hpp"
#endif
#ifdef FALCON_ENABLE_METALINK_PLUGIN
#include "../plugins/metalink/metalink_handler.hpp"
#endif

namespace falcon {

std::vector<BuiltinProtocolInfo> describe_builtin_protocols() {
    std::vector<BuiltinProtocolInfo> protocols;

#if defined(FALCON_ENABLE_HTTP_PLUGIN) || defined(FALCON_ENABLE_HTTP)
    protocols.push_back({"http", "HTTP/HTTPS", {"http", "https"}, true, true});
#else
    protocols.push_back({"http", "HTTP/HTTPS", {"http", "https"}, false, false});
#endif

#ifdef FALCON_ENABLE_FTP_PLUGIN
    protocols.push_back({"ftp", "FTP/FTPS", {"ftp", "ftps"}, true, true});
#else
    protocols.push_back({"ftp", "FTP/FTPS", {"ftp", "ftps"}, false, false});
#endif

#ifdef FALCON_ENABLE_BT_PLUGIN
    protocols.push_back({"bittorrent", "BitTorrent/Magnet", {"magnet", "torrent", "bittorrent"}, true, false});
#else
    protocols.push_back({"bittorrent", "BitTorrent/Magnet", {"magnet", "torrent", "bittorrent"}, false, false});
#endif

#ifdef FALCON_ENABLE_SFTP_PLUGIN
    protocols.push_back({"sftp", "SFTP", {"sftp"}, true, true});
#else
    protocols.push_back({"sftp", "SFTP", {"sftp"}, false, false});
#endif

#ifdef FALCON_ENABLE_WEBDAV_PLUGIN
    protocols.push_back({"webdav", "WebDAV", {"dav", "davs"}, true, true});
#else
    protocols.push_back({"webdav", "WebDAV", {"dav", "davs"}, false, false});
#endif

#ifdef FALCON_ENABLE_THUNDER_PLUGIN
    protocols.push_back({"thunder", "Thunder", {"thunder", "thunderxl"}, true, false});
#else
    protocols.push_back({"thunder", "Thunder", {"thunder", "thunderxl"}, false, false});
#endif

#ifdef FALCON_ENABLE_QQDL_PLUGIN
    protocols.push_back({"qqdl", "QQDL", {"qqlink"}, true, false});
#else
    protocols.push_back({"qqdl", "QQDL", {"qqlink"}, false, false});
#endif

#ifdef FALCON_ENABLE_FLASHGET_PLUGIN
    protocols.push_back({"flashget", "FlashGet", {"flashget"}, true, false});
#else
    protocols.push_back({"flashget", "FlashGet", {"flashget"}, false, false});
#endif

#ifdef FALCON_ENABLE_ED2K_PLUGIN
    protocols.push_back({"ed2k", "ED2K", {"ed2k"}, true, false});
#else
    protocols.push_back({"ed2k", "ED2K", {"ed2k"}, false, false});
#endif

#ifdef FALCON_ENABLE_HLS_PLUGIN
    protocols.push_back({"hls", "HLS", {"m3u8"}, true, false});
#else
    protocols.push_back({"hls", "HLS", {"m3u8"}, false, false});
#endif

#ifdef FALCON_ENABLE_DASH_PLUGIN
    protocols.push_back({"dash", "DASH", {"mpd"}, true, false});
#else
    protocols.push_back({"dash", "DASH", {"mpd"}, false, false});
#endif

#ifdef FALCON_ENABLE_METALINK_PLUGIN
    protocols.push_back({"metalink", "Metalink", {"meta4", "metalink"}, true, false});
#else
    protocols.push_back({"metalink", "Metalink", {"meta4", "metalink"}, false, false});
#endif

    return protocols;
}

namespace {

#if defined(FALCON_ENABLE_BT_PLUGIN) && defined(FALCON_USE_LIBTORRENT)
// libtorrent's session listens on 6881 at construction. Keep it silent until a
// BT native session is actually created so download-only instances never open
// listening sockets before capability checks allow a BT task.
constexpr const char* kBtDefaultListenInterfaces = "0.0.0.0:6881,[::]:6881";
#endif

void register_native_session_route(ProtocolRegistry& registry,
                                   const std::string& name,
                                   std::vector<std::string> schemes) {
    NativeProtocolRegistration entry;
    entry.protocol_name = name;
    entry.supported_schemes = std::move(schemes);
    entry.can_handle = [name, &registry](const std::string& url) {
        auto* h = registry.get_handler(name);
        return h && h->can_handle(url);
    };
    entry.create_session = [name, &registry](const TransferSessionParameters& p) {
        auto* h = registry.get_handler(name);
        auto* provider = h
            ? dynamic_cast<ITransferSessionProvider*>(h) : nullptr;
        if (!provider) {
            throw UnsupportedProtocolException(
                "Built-in protocol has no native session provider: " + name);
        }
#if defined(FALCON_ENABLE_BT_PLUGIN) && defined(FALCON_USE_LIBTORRENT)
        if (name == "bittorrent") {
            if (auto* bt = dynamic_cast<protocols::BitTorrentHandler*>(h)) {
                bt->set_listen_interfaces(kBtDefaultListenInterfaces);
            }
        }
#endif
        auto session = provider->create_session(p);
        if (!session) {
            throw UnsupportedProtocolException(
                "Built-in protocol declined native session: " + name);
        }
        return session;
    };
    registry.register_session_factory(std::move(entry));
}

} // namespace

void register_builtin_protocol_handlers(ProtocolRegistry& registry) {
    std::vector<std::unique_ptr<IProtocolHandler>> handlers;
#if defined(FALCON_ENABLE_HTTP_PLUGIN) || defined(FALCON_ENABLE_HTTP)
    handlers.push_back(protocols::create_http_handler());
#endif
#ifdef FALCON_ENABLE_FTP_PLUGIN
    handlers.push_back(protocols::create_ftp_handler());
#endif
#ifdef FALCON_ENABLE_BT_PLUGIN
    auto bt_handler = protocols::create_bittorrent_handler();
#ifdef FALCON_USE_LIBTORRENT
    if (bt_handler) {
        if (auto* bt = dynamic_cast<protocols::BitTorrentHandler*>(bt_handler.get())) {
            bt->set_listen_interfaces("");
        }
    }
#endif
    handlers.push_back(std::move(bt_handler));
#endif
#ifdef FALCON_ENABLE_SFTP_PLUGIN
    handlers.push_back(protocols::create_sftp_handler());
#endif
#ifdef FALCON_ENABLE_WEBDAV_PLUGIN
    handlers.push_back(protocols::create_webdav_handler());
#endif
#ifdef FALCON_ENABLE_ED2K_PLUGIN
    handlers.push_back(protocols::create_ed2k_handler());
#endif
#ifdef FALCON_ENABLE_THUNDER_PLUGIN
    handlers.push_back(protocols::create_thunder_handler());
#endif
#ifdef FALCON_ENABLE_QQDL_PLUGIN
    handlers.push_back(protocols::create_qqdl_handler());
#endif
#ifdef FALCON_ENABLE_FLASHGET_PLUGIN
    handlers.push_back(protocols::create_flashget_handler());
#endif
#ifdef FALCON_ENABLE_HLS_PLUGIN
    handlers.push_back(protocols::create_hls_handler());
#endif
#ifdef FALCON_ENABLE_DASH_PLUGIN
    handlers.push_back(protocols::create_dash_handler());
#endif
#ifdef FALCON_ENABLE_METALINK_PLUGIN
    handlers.push_back(protocols::metalink::create_metalink_handler());
#endif

    // DLC-104j: builtin protocols also register native session factory routes; TaskManager uses metadata and
    // native factory table creates sessions; handlers_ kept until 104k removes legacy table.
    for (auto& handler : handlers) {
        if (!handler) continue;
        const std::string name = handler->protocol_name();
        const auto schemes = handler->supported_schemes();
        registry.register_handler(std::move(handler));
        register_native_session_route(registry, name, schemes);
    }
}

} // namespace falcon
