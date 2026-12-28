# Protocol Support

Falcon organizes transfer capabilities in layers around one engine: core transfer protocols are enabled by default, P2P and multi-source capabilities run on the same engine, private protocol families are optional compatibility plugins, and object storage plus resource browsing are provided by the storage package. The status below reflects the current codebase and top-level build configuration (`FALCON_ENABLE_*` in `CMakeLists.txt`).

## Supported protocols

| Layer | Protocol | Default | Notes |
|------|------|------|------|
| **1 · Core transfer** | HTTP/HTTPS | On | V1/libcurl engine, resume, segmented downloads, proxies |
| **1 · Core transfer** | FTP/FTPS | On | Active/passive modes, REST resume |
| **1 · Core transfer** | SFTP | On (requires libssh2) | known_hosts verification, resume |
| **1 · Core transfer** | WebDAV | On | `dav`/`davs`; the storage layer also provides a WebDAV browser |
| **2 · P2P and multi-source** | BitTorrent/Magnet | On (requires OpenSSL; libtorrent-rasterbar is optional) | Magnet and torrent handling; DHT and transport details vary by backend |
| **2 · P2P and multi-source** | Metalink | On | RFC 5854 `.meta4` / Metalink3 `.metalink`, multi-mirror P2SP segmentation with pre-publish hash verification |
| **3 · Link compatibility** | Thunder (`thunder://`) | On | Wrapped links decode and delegate to the shared entry; download acceptance-verified on CLI/daemon/desktop |
| **3 · Link compatibility** | QQDL / FlashGet | On | Wrapped links decode and delegate to the shared entry; verified through the shared entry against a local source (QQDL: GID-only links report the discontinued resolver service) |
| **3 · Compatibility protocols** | ED2K / HLS-DASH | Optional | Off by default in the root build; implementations and separate acceptance scope are tracked in the protocol docs and `todo.md` |
| **Resource access** | S3 / OSS / COS / Kodo / Upyun | On | Object storage (SigV4), MinIO / RustFS private gateways, remote browsing, and resource search |

## Basic protocols

### HTTP/HTTPS

The most common download protocol, with comprehensive Falcon support:

- Resume
- Multi-threaded segmented downloads
- Speed limiting
- Custom HTTP headers
- Proxy support
- Authentication support

[Read the full documentation →](./http.md)

### FTP/FTPS

Traditional file transfer:

- Active and passive modes
- Anonymous and authenticated login
- FTPS (explicit TLS) support

[Read the full documentation →](./ftp.md)

## P2P protocols

### BitTorrent

BitTorrent is enabled by default in the root build. OpenSSL is required; when
libtorrent-rasterbar is found, the plugin uses it for the data plane. Without it,
the build reports a limited fallback rather than claiming equivalent capability:

- Magnet links and `.torrent` files
- DHT and peer discovery depend on the selected backend and its build options
- Optional file selection, seeding (seed-ratio / seed-time)
- A limited C++ path is available without libtorrent; it must not be described as feature-equivalent

[Read the full documentation →](./bittorrent.md)

### ED2K

The codebase contains ED2K-related implementations, but the default build normally disables them:

- File-link support
- Server connections
- Source exchange
- AICH verification

## Private protocols

### Thunder

Private-protocol implementations in the codebase:

- Classic `thunder://` links — default on; download acceptance-verified through the shared entry on CLI, daemon, and desktop
- Offline `thunderxl://` links — complex private payloads rejected with a clear error

[Read the full documentation →](./private.md)

### QQDL (QQ Xuanfeng)

Tencent's download protocol:

- Standard `qqlink://` links (Base64-wrapped original-site URLs)
- GID-form links with an explicit original-site URL (GID-only links report the discontinued offline resolver service)
- Download verified through the shared entry against a local source

### FlashGet

The legacy downloader protocol:

- Full `flashget://` format (Base64 with paired `[FLASHGET]` markers)
- Short `fg://` format
- Query params preserved byte-exact; download verified through the shared entry against a local source

## Streaming protocols

### HLS/DASH

The codebase retains HLS/DASH-related implementations:

- `.m3u8` playlist parsing
- `.mpd` manifest recognition
- Segment-by-segment download and merge
- Relative-address resolution inside playlists

[Read the full documentation →](./streaming.md)

## Enabling protocols at build time

Control compiled protocols with CMake options (the first six and the wrapped-link plugins Thunder, QQDL, and FlashGet default to ON; ED2K and HLS default to OFF):

```bash
cmake -B build \
  -DFALCON_ENABLE_HTTP=ON \
  -DFALCON_ENABLE_FTP=ON \
  -DFALCON_ENABLE_BITTORRENT=ON \
  -DFALCON_ENABLE_SFTP=ON \
  -DFALCON_ENABLE_WEBDAV=ON \
  -DFALCON_ENABLE_METALINK=ON \
  -DFALCON_ENABLE_THUNDER=ON \
  -DFALCON_ENABLE_QQDL=ON \
  -DFALCON_ENABLE_FLASHGET=ON \
  -DFALCON_ENABLE_ED2K=ON \
  -DFALCON_ENABLE_HLS=ON
```

> Missing dependencies affect features differently: BitTorrent requires OpenSSL and may use a limited path without libtorrent-rasterbar; SFTP is disabled if libssh2 is missing. HTTP/FTP/WebDAV use libcurl.

## Checking supported protocols

The most reliable current method is to inspect the `FALCON_ENABLE_*` options passed to the build and whether the corresponding plugin was enabled in the configuration log.

## Protocol comparison

| Protocol | Resource usage | Typical scenario |
|------|----------|----------|
| HTTP/HTTPS | Low | Web and file downloads |
| FTP | Low | Enterprise file sharing |
| BitTorrent | High | Large-file distribution |
| ED2K | Medium | Legacy resource sharing |
| Thunder/FlashGet | Medium | Chinese-language resources |
| HLS/DASH | Medium | Video on demand |

Speed and stability depend on the origin and network conditions; the protocols themselves do not support a single universal score, so there is no star-rating column.

::: tip Choosing a protocol
- **Everyday downloads**: use HTTP/HTTPS.
- **Large files**: use BitTorrent.
- **Chinese-language resources**: use Thunder links.
- **Video**: use HLS/DASH.
:::
