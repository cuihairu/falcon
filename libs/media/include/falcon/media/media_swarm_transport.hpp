/**
 * @file media_swarm_transport.hpp
 * @brief MED-008 optional libcurl HTTP transport for the standalone Swarm client
 *
 * Compiled only when CURL::libcurl is available. Independent hosts may inject
 * their own MediaSwarmTransport instead and avoid libcurl entirely.
 */
#pragma once

#include <string>

#include <falcon/media/media_swarm_client.hpp>

namespace falcon::media {

struct MediaSwarmCurlOptions {
    std::string base_url = "http://127.0.0.1:0";  // no trailing slash
    std::string rpc_path = "/jsonrpc";
    std::string bearer_token;
    long timeout_ms = 5000;
};

/// Returns a thread-safe transport that POSTs the JSON-RPC body over HTTP.
/// Returns an empty MediaSwarmTransport on invalid options.
MediaSwarmTransport make_curl_media_swarm_transport(
    const MediaSwarmCurlOptions& options);

} // namespace falcon::media
