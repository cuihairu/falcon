#include <falcon/protocols/builtin_handlers.hpp>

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

void register_builtin_protocol_handlers([[maybe_unused]] ProtocolRegistry& registry) {
#if defined(FALCON_ENABLE_HTTP_PLUGIN) || defined(FALCON_ENABLE_HTTP)
    registry.register_handler(protocols::create_http_handler());
#endif

#ifdef FALCON_ENABLE_FTP_PLUGIN
    registry.register_handler(protocols::create_ftp_handler());
#endif

#ifdef FALCON_ENABLE_BT_PLUGIN
    registry.register_handler(protocols::create_bittorrent_handler());
#endif

#ifdef FALCON_ENABLE_SFTP_PLUGIN
    registry.register_handler(protocols::create_sftp_handler());
#endif

#ifdef FALCON_ENABLE_WEBDAV_PLUGIN
    registry.register_handler(protocols::create_webdav_handler());
#endif

#ifdef FALCON_ENABLE_ED2K_PLUGIN
    registry.register_handler(protocols::create_ed2k_handler());
#endif

#ifdef FALCON_ENABLE_THUNDER_PLUGIN
    registry.register_handler(protocols::create_thunder_handler());
#endif

#ifdef FALCON_ENABLE_QQDL_PLUGIN
    registry.register_handler(protocols::create_qqdl_handler());
#endif

#ifdef FALCON_ENABLE_FLASHGET_PLUGIN
    registry.register_handler(protocols::create_flashget_handler());
#endif

#ifdef FALCON_ENABLE_HLS_PLUGIN
    registry.register_handler(protocols::create_hls_handler());
#endif
#ifdef FALCON_ENABLE_DASH_PLUGIN
    registry.register_handler(protocols::create_dash_handler());
#endif

#ifdef FALCON_ENABLE_METALINK_PLUGIN
    registry.register_handler(protocols::metalink::create_metalink_handler());
#endif
}

} // namespace falcon
