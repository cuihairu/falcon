<div align="center">

  <img src="./assets/falcon.png" alt="Falcon Logo" width="64" height="64"/>

  # Falcon

<p align="center"><a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache%202.0-blue.svg" alt="License"></a> <a href="https://cuihairu.github.io/falcon/"><img src="https://img.shields.io/badge/docs-online-blue" alt="Docs"></a> <a href="https://github.com/cuihairu/falcon/actions/workflows/cmake-multi-platform.yml"><img src="https://github.com/cuihairu/falcon/actions/workflows/cmake-multi-platform.yml/badge.svg" alt="Build Status"></a> <a href="https://codecov.io/gh/cuihairu/falcon"><img src="https://codecov.io/gh/cuihairu/falcon/branch/main/graph/badge.svg" alt="codecov"></a> <a href="https://github.com/cuihairu/falcon/actions/workflows/nightly-build.yml"><img src="https://github.com/cuihairu/falcon/actions/workflows/nightly-build.yml/badge.svg" alt="Nightly"></a> <a href="https://github.com/cuihairu/falcon"><img src="https://img.shields.io/badge/platform-Linux%20%7C%20macOS%20%7C%20Windows-lightgrey.svg" alt="Platform"></a> <a href="https://isocpp.org/"><img src="https://img.shields.io/badge/C%2B%2B-17-00599C.svg" alt="C++17"></a> <a href="https://doc.qt.io/"><img src="https://img.shields.io/badge/Qt-6.2%2B-41CD52.svg" alt="Qt 6.2+"></a> <a href="https://github.com/cuihairu/falcon/releases"><img src="https://img.shields.io/badge/status-in%20development-orange.svg" alt="Status: in development"></a></p>

  **The Universal Resource Transfer Engine**

  A cross-platform C++ engine for downloading and accessing resources across
  HTTP, FTP, SFTP, WebDAV, object storage, and P2P networks — packaged as a
  CLI, a daemon, and a desktop app. The transfer stack is built on open-source
  components: libcurl, OpenSSL, libtorrent, and libssh2 carry the protocol data
  planes, with a single V1 libcurl-based download engine and a Falcon
  CLI/RPC surface.

  [中文](README.zh.md) | [English](README.md)
</div>

## Documentation & design

- [Documentation site](https://cuihairu.github.io/falcon/) · [中文文档站](https://cuihairu.github.io/falcon/zh/)
- Repository notes: [English](docs/README.md) · [简体中文](docs/zh/README.md)
- [Interactive UI prototype](docs/design/ui-next/index.html) · [Prototype notes](docs/design/ui-next/README.zh.md)
- [Contributing](CONTRIBUTING.md) · [License](LICENSE)

## User Interface

The current desktop design is the ui-next interactive prototype: warm orange
is the default accent, with cold blue and graphite green switchable, plus
light / dark / system modes and table & card task views. The screenshots below
are exported from that prototype:

<p align="center">
  <img src="docs/public/design/ui-next/screens/warm-dark/048-settings-current.png" alt="Falcon settings · current warm dark prototype" width="49%"/>
  <img src="docs/public/design/ui-next/screens/warm-light/026-settings-current.png" alt="Falcon settings · current warm light prototype" width="49%"/>
</p>

The full gallery (25 core screens × three themes × light/dark, 150 shots) lives in
[`docs/public/design/ui-next/screens/`](docs/public/design/ui-next/screens/) and on the
[docs site](https://cuihairu.github.io/falcon/). The design notes and decisions are
in [docs/design/ui-next/README.zh.md](docs/design/ui-next/README.zh.md). The two
current warm settings references above are maintained alongside that historical
gallery.

## Features

- **Single Download Engine (V1)**
  - libcurl-based, multi-threaded segmented downloading, resume, per-task and global
    speed limits, retries, task timeouts, overwrite protection, and atomic
    temporary-file publishing; no engine-version switch — all transfers use the
    libcurl data plane
- **Multi-Protocol Support** organized in tiers around a single transfer core:

  | Tier | Protocols | Role |
  |------|-----------|------|
  | **1 · Core transfer** (default on) | HTTP/HTTPS, FTP/FTPS, SFTP, WebDAV | File transfer: resume, segmented downloading, speed limits, proxies |
  | **2 · P2P & multi-source** (default on) | BitTorrent/Magnet, Metalink | Piece-level P2P (libtorrent), mirror lists with whole-file hash verification; multi-source segmented transfers (P2SP) are not enabled today |
  | **3 · Link compatibility** (Thunder, QQDL, FlashGet default on) | Thunder (`thunder://`), QQDL, FlashGet, ED2K, HLS/DASH | Thunder/QQDL/FlashGet: wrapped links decoded and delegated to the shared entry (Thunder download acceptance-verified on CLI, daemon, and desktop; QQDL/FlashGet verified through the shared entry against a local source). ED2K passed aMule interoperability tests and is disabled by default. HLS/DASH download is pending |
  | **Resource access** (default on) | S3, OSS, COS, Kodo, Upyun | Object storage with SigV4, remote browsing, resource search |
- **Metalink**: RFC 5854 `.meta4` / Metalink3 `.metalink` mirror lists with whole-file
  hash verification before publish; multi-source segmented downloading is not enabled today
- **Daemon & RPC Service** (`falcon-daemon`): Falcon JSON-RPC over HTTP +
  WebSocket on a single port, live event stream (download start /
  pause / complete / error / progress), SQLite task persistence with restart recovery,
  `daemon.json` config with SIGHUP hot reload, MCP tool endpoint (`/mcp`) for AI hosts
- **P2SP network** (`falcon-swarmd`): standalone rendezvous service for peer discovery
  (Ed25519 challenge auth, Bearer + rate limiting, group tokens, blacklist), daemon
  `p2sp.share` announces swarm-enabled downloads to the rendezvous with TTL renewal and
  retract on completion, inbound read-only data service (`GET /by-sha256/<hex>` with
  Range) for peers to pull verified files, swarm sources discovered/announced
  (NAT-filtered, hash-verified, query plane works even with sharing off; multi-source
  mirror pulling not enabled today), RPC
  `falcon.swarm.status`/`falcon.swarm.setShare`, CLI `--swarm-server` single-shot
  announce; default off
- **Desktop Application** (Qt6): Fluent-design UI, light/dark themes, frameless window,
  table & grid task views, cloud storage browsing, resource search, dual backend
  (in-process engine or daemon RPC with WebSocket event refresh)
- **CLI** (`falcon-cli`): 60+ aria2-compatible parameters, batch input files, JSON config
- **Browser Extension** (Chromium + Firefox, MV3): download takeover, context-menu
  download, batch link collection, and **media sniffing** — video/audio/HLS
  `.m3u8`/DASH `.mpd` requests detected per tab, optional `ts`/`m4s` segments,
  one-click send to desktop app or daemon. Takeover is conservative by default:
  only a safe whitelist of real download types (zip/exe/mp4/pdf etc.) above a
  1 MB size floor is intercepted, so page assets are left alone (`*` restores
  full takeover); see
  [`apps/browser_extension/`](apps/browser_extension/README.md)
- **Performance characteristics**:
  - Multi-connection segmented downloading with adaptive sizing
  - Non-blocking I/O with event-driven architecture
  - Connection pooling for reduced latency
  - Speed control and bandwidth throttling (global & per-task)
- **Advanced Features**:
  - File hash verification (MD5/SHA1/SHA256/SHA512)
  - Resume support for interrupted downloads
  - Multi-mirror failover
  - HTTP proxy (plain and CONNECT tunneling) & SOCKS5
- **Cloud Storage Integration**:
  - Amazon S3, Alibaba Cloud OSS, Tencent COS, Qiniu Kodo, Upyun
  - Custom endpoints for MinIO / RustFS / private-gateway deployments (AWS SigV4 signing)
  - Object upload via the S3 / SFTP / SMB / WebDAV browsers
- **Remote Resource Browsing**: Browse FTP/S3/OSS/COS/Kodo/Upyun/WebDAV/SMB/SFTP directories
- **Resource Search**: Built-in search provider framework for torrent and file resources
- **Device Pairing & Transfer**: Pair desktop/daemon instances with one-time
  pairing codes, keep a paired-device ledger with online/offline state, and send
  downloaded files to an online device from the task list (transfer progress rows
  in the desktop UI). Interim transport rides the daemon RPC link (frame pump,
  end-to-end verified); direct NAT-punched transfer is in progress (candidate
  exchange + encrypted channel pending).
- **Secure Configuration**: AES-256-GCM encrypted credential storage with master password protection

## Quick Start

### One-Line Install (Nightly)

Installs the desktop app from the daily build (anonymous download, idempotent — rerun to upgrade):

```bash
# Linux / macOS
curl -fsSL https://raw.githubusercontent.com/cuihairu/falcon/main/scripts/install.sh | bash
```

```powershell
# Windows (PowerShell 5.1+)
irm https://raw.githubusercontent.com/cuihairu/falcon/main/scripts/install.ps1 | iex
```

| Platform | Artifact | Notes |
|----------|----------|-------|
| Linux x86_64 | `falcon-desktop-nightly-x86_64.AppImage` | Installed to `~/.local/bin/falcon-desktop` |
| Linux ARM64 | `falcon-desktop-nightly-aarch64.AppImage` | Installed to `~/.local/bin/falcon-desktop` |
| macOS Apple Silicon | `falcon-desktop-macos-arm64-nightly.dmg` | Installed to `/Applications`; right-click → Open on first launch (ad-hoc signed, not notarized) |
| Windows x64 | `falcon-desktop-setup-nightly.exe` | Inno Setup installer, run silently to `Program Files`; user PATH (registry) + Start menu shortcut; legacy `%LOCALAPPDATA%\Falcon` zip layouts are cleaned up automatically |
| macOS Intel | — | Not built yet; use the source build below |

### Browser Extension (Chromium: Chrome / Edge / Brave)

The nightly release also ships the MV3 browser extension
(`falcon-nightly-extension.zip`) from the [Releases](https://github.com/cuihairu/falcon/releases)
page. One package covers every Chromium-based browser — same manifest, same
build. Firefox uses a different extension runtime and gets its own package
(see below); Safari is planned but not yet built (see the roadmap row for
the work needed).

Browsers cannot load a zip directly, so unzip it first:

1. Download and unzip the archive into a directory (do not delete it afterwards).
2. Open `chrome://extensions` (Edge: `edge://extensions`).
3. Turn on **Developer mode** and click **Load unpacked** (加载已解压的扩展程序).
4. Select the unzipped directory — the one containing `manifest.json` at its
   root.

### Browser Extension (Firefox)

Nightly also ships `falcon-nightly-extension-firefox.zip` (Firefox 115+),
built from the same source with a patched manifest (event-page background
scripts, gecko id). Firefox only supports temporary add-on loading here:

1. Download and unzip the archive into a directory (do not delete it afterwards).
2. Open `about:debugging#/runtime/this-firefox`.
3. Click **Load Temporary Add-on…** and pick `manifest.json` inside the
   unzipped directory.
4. The add-on disappears when Firefox restarts — reload it the same way.
   (Permanent install needs listing on addons.mozilla.org; pending a
   Mozilla account, see the roadmap.)

To build the extension from a source checkout instead, load the
`apps/browser_extension/` directory directly.

### OpenWrt / iStoreOS (ipk + LuCI)

The nightly release ships statically linked musl ipk packages (`falcon_*_x86_64.ipk`,
`falcon_*_aarch64.ipk`, `luci-app-falcon_*_all.ipk`, `app-meta-falcon_*_all.ipk`,
`SHA256SUMS`). They provide the daemon with a Falcon JSON-RPC API, a
procd init and a LuCI transfer panel:

```bash
# on the router (verify checksums first, then install all three)
opkg install falcon_*_x86_64.ipk luci-app-falcon_*_all.ipk app-meta-falcon_*_all.ipk
```

1. Enable and start: set `falcon.falcon.enabled=1` in LuCI (Services → Falcon)
   or `uci set falcon.falcon.enabled=1 && uci commit falcon`, then
   `/etc/init.d/falcon start`. The procd init renders `/var/etc/falcon-daemon.json`
   from UCI on every start.
2. Transfer panel: Services → Falcon shows service state, active transfers
   (`falcon.task.active`), global stats and recent logs; tasks can be added,
   paused, resumed and removed via the daemon JSON-RPC.
3. `/etc/config/falcon` and `/etc/init.d/falcon` are conffiles — upgrades keep
   your edits. RPC listens on `127.0.0.1:6800` by default (set
   `falcon.falcon.rpc_listen_host` to expose it to your LAN).
4. `app-meta-falcon` carries the iStore app metadata (icon + manifest) for
   listing in the iStore app store.

### Relay server (Docker)

The `falcon-relay` image runs the headless `falcon-swarmd` swarm rendezvous
service — the signaling face for P2SP peer discovery, and the deployment base
for the encrypted relay-forwarding plane (device-to-device transfer through a
public host; that forwarding path lands with DDC-003, the container is its
skeleton today). The relay only ever sees signed control traffic, keeps
session state in memory, and by contract must never hold plaintext payloads —
so the image has a `/config` volume and deliberately no storage volume.

```bash
# from a falcon checkout:
docker build -f apps/swarmd/docker/Dockerfile -t falcon-relay:local .
echo "FALCON_SWARM_SERVER_TOKEN=change-me" > .env
docker compose -f apps/swarmd/docker/docker-compose.yml up -d

curl http://127.0.0.1:7800/v1/health   # -> {"peers":0,"status":"ok"}
```

`docker-compose.with-daemon.yml` in the same directory runs relay + daemon on
one machine (the intranet validation shape). Multi-arch tarballs
(`falcon-relay-nightly-amd64.tar` / `falcon-relay-nightly-arm64.tar`) ship
with the nightly release — `docker load -i`, same as the NAS daemon image.
Details: `apps/swarmd/docker/README.md`.

Nightly server images are also published to GitHub Container Registry. The
account service is available as `ghcr.io/cuihairu/falcon-accountd:nightly`,
the NAS daemon as `ghcr.io/cuihairu/falcon-daemon:nightly`, and the relay as
`ghcr.io/cuihairu/falcon-relay:nightly`.

### Build from Source

```bash
# Clone repository
git clone https://github.com/cuihairu/falcon.git
cd falcon

# Build from source
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

All nightly CI builds are attached to the
[Releases](https://github.com/cuihairu/falcon/releases) page (rolling `nightly` tag).

### Basic Usage

```bash
# Simple download
falcon-cli https://example.com/file.zip

# Multi-threaded download (5 connections)
falcon-cli -x 5 https://example.com/large_file.iso

# Download with speed limit (1MB/s)
falcon-cli --max-download-limit=1M https://example.com/video.mp4

# Resume behavior is enabled by default; explicit aria2-style switch is also supported
falcon-cli --continue true https://example.com/partial.zip

# Batch input with concurrent tasks
falcon-cli -i urls.txt -j 3

# Custom headers and proxy
falcon-cli --proxy http://127.0.0.1:7890 \
  -H "Authorization: Bearer TOKEN" \
  https://example.com/file.bin

```

### aria2-Compatible Parameters

```bash
# Connection settings
falcon-cli -x 16 -s 16 --min-split-size=1M https://example.com/file.zip
# -x: Max connections per task
# -s: alias of -x (aria2 --split; same per-task connection count)

# Retry settings
falcon-cli -r 5 --retry-wait 10 https://example.com/file.zip

# Timeout settings
falcon-cli --timeout 30 https://example.com/file.zip

# HTTP authentication
falcon-cli --http-user=user --http-passwd=pass https://example.com/file.zip

# User agent
falcon-cli --user-agent="Falcon/1.0" https://example.com/file.zip

# Output directory and file name
falcon-cli -d /tmp/downloads -o custom_name.zip https://example.com/file.zip
```

Run `falcon-cli --help` for the full parameter list.

## Supported Protocols

| Protocol | Status | Description |
|----------|--------|-------------|
| HTTP/HTTPS | Enabled | Standard web protocols with resume support |
| FTP/FTPS | Enabled | File Transfer Protocol with passive mode |
| Metalink | Enabled | RFC 5854 `.meta4` / Metalink3 `.metalink` mirror lists with whole-file hash verification |
| SFTP | Enabled | libssh2 data plane with known_hosts verification and resume |
| WebDAV | Enabled | `dav://` / `davs://` over libcurl with Basic/Digest auth and resume |
| BitTorrent | Enabled | libtorrent data plane (falls back to the built-in pure-C++ mode when absent) |
| Thunder | Enabled by default | Classic `thunder://` links (Base64 `AA..ZZ`): parsed and delegated to the shared download entry; download acceptance-verified on CLI, daemon, and desktop (signed-URL params pass through byte-exact). Real-world client-fingerprint suffixes are still rejected by the strict Base64 decode |
| QQDL | Enabled by default | Wrapped links wired into the shared entry: GID-form links with an explicit original-site URL download locally; GID-only links report the discontinued resolver service explicitly. Verified through the shared entry against a local source |
| FlashGet | Enabled by default | `flashget://` / `fg://` wired into the shared entry: paired `[FLASHGET]` markers stripped, query params preserved byte-exact. Verified through the shared entry against a local source |
| ED2K | Optional plugin | Peer and source discovery downloads, verification, and resume passed aMule interoperability tests. Disabled by default |
| HLS/DASH | Optional plugin | M3U8 parsing and URL detection are present. Media download is unimplemented and the plugin is off by default |

## Cloud Storage Support

Library-level browsing is implemented for Amazon S3, Alibaba Cloud OSS, Tencent COS,
Qiniu Kodo, and Upyun (`libs/storage`): listing, tree views, object info,
mkdir / rename / recursive delete, quota queries, and custom-endpoint (MinIO /
RustFS / private-gateway) support with AWS Signature V4 request signing for
S3-compatible services that require authentication. The desktop application ships a
cloud storage page backed by these modules.

> **Note**: the CLI currently does not expose storage-browsing commands. Flags like
> `--list`, `--tree`, `--search`, `--add-config`, `--set-master-password` shown in some
> older examples are **not implemented** — use the desktop GUI or call the libraries
> directly.

## Secure Configuration

`libfalcon-drives` provides an encrypted configuration manager (SQLite-backed,
AES-256-GCM credential encryption protected by a master password). The desktop
application uses it in its settings page. CLI management commands are not exposed yet.
The implementation ships as a runtime plugin (`plugins/drives/config_storage`);
the `falcon_drives` facade itself links no third-party libraries.

## Advanced Features

### Resource Search
`libfalcon-drives` includes a search provider framework (`resource_search`): a provider
interface with URL validation, magnet-link parsing, filtering/sorting/truncation, and a
generic crawler-backed provider. CLI search commands are not implemented yet; see the
library API for integration.

### Remote Directory Browsing
`libfalcon-storage` implements the `ResourceBrowser` interface for FTP, S3, OSS,
COS, Kodo, and Upyun — format-tree/table listings, path validation, and recursive
operations. The desktop cloud storage page is built on it.

### MCP Tool Server
The daemon exposes an MCP (Model Context Protocol) endpoint at `POST /mcp` (Streamable
HTTP, same port as the RPC). AI hosts such as Claude Desktop or Cursor can list and call
10 download tools (`falcon_add_download`, `falcon_list_tasks`, `falcon_get_task`,
pause/resume/remove, pause_all/resume_all, global stats, task files) plus global-option
and seeding tools (13 total) — add a URL and ask
"what's the progress?" in natural language. Enable it with `--enable-mcp` or
`daemon.json` `"mcp": {"enabled": true}`; auth reuses `rpc.secret` via
`Authorization: Bearer` (the endpoint refuses all requests when no secret is configured).
Host-side configuration (Streamable HTTP):

```json
{
  "mcpServers": {
    "falcon": {
      "url": "http://127.0.0.1:6800/mcp",
      "headers": { "Authorization": "Bearer <your rpc.secret>" }
    }
  }
}
```

Stage 2 is complete (stdio wrapper `falcon-mcp`, SSE progress subscription via
`GET /mcp`, global-option and seeding tools); see
[docs/developer/mcp-server.md](docs/developer/mcp-server.md) for the full contract.

## Architecture

Falcon follows a modular architecture around a single V1 download engine:

```mermaid
graph TD
    APP["<b>Applications</b><br/>falcon-cli · falcon-daemon · desktop (Qt6)"]
    CORE["<b>Falcon Core</b><br/>V1 DownloadEngine · TaskManager<br/>ProtocolRegistry · EventDispatcher"]
    PROTO["<b>libfalcon-protocols</b><br/>HTTP · FTP · BitTorrent · Metalink · HLS · private protocols"]
    STOR["<b>libfalcon-storage</b><br/>S3 · OSS · COS · Kodo · Upyun resource browsing"]
    DRV["<b>libfalcon-drives</b><br/>cloud drives · resource search · encrypted config"]
    INFRA["<b>Infrastructure</b><br/>libcurl · OpenSSL · libtorrent · spdlog · SQLite · nlohmann/json"]

    APP --> CORE
    PROTO --> CORE
    STOR --> CORE
    DRV --> CORE
    CORE --> INFRA
```

### Engine and Event Model

Falcon uses a single V1 download engine built around `DownloadEngine`, `TaskManager`,
and `ProtocolRegistry`:

1. **Task Execution**: `TaskManager` queues tasks and runs them through protocol handlers
2. **Protocol Routing**: `ProtocolRegistry` dispatches each URL to the matching handler
3. **Segmented Transfers**: the libcurl-based HTTP/FTP handler performs multi-threaded
   segmented downloads with resume
4. **Event Reporting**: `EventDispatcher` delivers status, progress, and completion
   callbacks to listeners

## Development

### Prerequisites
- CMake 3.15+
- C++17 compatible compiler (GCC 11+ / Clang 14+ / MSVC 2019+ recommended)
- libcurl 7.68+
- OpenSSL 1.1.1+
- nlohmann/json 3.10+
- spdlog 1.9+
- SQLite 3.35+
- libtorrent-rasterbar 2.0+ (optional, BitTorrent plugin)
- Qt 6 (optional, desktop application)

### Build Options
```bash
# Enable/disable components and protocol plugins
cmake -B build -S . \
  -DFALCON_BUILD_CLI=ON \
  -DFALCON_BUILD_DAEMON=ON \
  -DFALCON_BUILD_DESKTOP=ON \
  -DFALCON_ENABLE_HTTP=ON \
  -DFALCON_ENABLE_FTP=ON \
  -DFALCON_ENABLE_METALINK=ON \
  -DFALCON_ENABLE_BITTORRENT=ON \
  -DFALCON_ENABLE_SFTP=ON \
  -DFALCON_ENABLE_WEBDAV=ON \
  -DFALCON_ENABLE_THUNDER=ON \
  -DFALCON_ENABLE_QQDL=ON \
  -DFALCON_ENABLE_FLASHGET=ON \
  -DFALCON_ENABLE_ED2K=ON \
  -DFALCON_ENABLE_HLS=ON \
  -DFALCON_ENABLE_CLOUD_STORAGE=ON \
  -DFALCON_ENABLE_RESOURCE_BROWSER=ON \
  -DFALCON_ENABLE_RESOURCE_SEARCH=ON \
  -DFALCON_ENABLE_CONFIG_MANAGER=ON
```

HTTP, FTP, BitTorrent, SFTP, WebDAV, Metalink, cloud storage, resource
browsing/search, the config manager, and the wrapped-link plugins (Thunder,
QQDL, FlashGet) are ON by default — wrapped links decode and delegate to the
shared entry (Thunder download passed acceptance on CLI/daemon/desktop;
QQDL/FlashGet are verified through the shared entry against a local source);
ED2K is opt-in and has passed aMule interoperability. The experimental HLS/DASH plugin is off by default.

## Contributing

We welcome contributions! Please see our [Contributing Guide](CONTRIBUTING.md) for details.

### Code Style
- Follow Google C++ Style Guide
- Use `clang-format` for code formatting
- Write unit tests for new features

## License

This project is licensed under the Apache License 2.0 - see the [LICENSE](LICENSE) file for details.

## Acknowledgments

- [libcurl](https://curl.se/) for HTTP/FTP/SFTP support
- [libtorrent](https://www.libtorrent.org/) for BitTorrent support
- [nlohmann/json](https://github.com/nlohmann/json) for JSON handling
- [spdlog](https://github.com/gabime/spdlog) for logging
- [OpenSSL](https://www.openssl.org/) for cryptographic operations
- [SQLite](https://sqlite.org/) for task persistence and configuration storage
- [Qt 6](https://www.qt.io/) for the desktop application

## Roadmap

### Completed
- [x] Single V1 download engine (libcurl data plane)
- [x] HTTP/HTTPS, FTP/FTPS plugins
- [x] Metalink downloads (mirror lists + whole-file hash verification; multi-source segmented pulling not enabled today)
- [x] CLI (60+ aria2-compatible options)
- [x] Daemon: Falcon JSON-RPC (HTTP + WebSocket event stream), SQLite persistence, SIGHUP hot reload, MCP tool endpoint (13 tools)
- [x] P2SP phase 1+2: falcon-swarmd rendezvous service, daemon announce/retract with TTL renewal, RPC falcon.swarm.status/setShare, CLI --swarm-server, inbound /by-sha256 data service, swarm source discovery/announce (NAT-filtered, hash-verified; multi-source mirror pulling not enabled today)
- [x] Desktop application (Qt6, Fluent design, light/dark themes, cloud drive browsing)
- [x] Thunder classic links: parsing + delegated download verified through the shared entry on CLI/daemon/desktop
- [x] Wrapped-link downloads (QQDL, FlashGet): verified through the shared entry against a local source
- [x] ED2K interoperability with aMule in an ED2K-enabled build
- [x] SFTP, WebDAV protocols (libssh2 / libcurl data planes)
- [x] Cloud storage browsing (S3, Alibaba Cloud OSS, Tencent COS, Qiniu Kodo, Upyun)
- [x] Resource search, encrypted configuration management
- [x] Browser extension (Chromium + Firefox, MV3): download takeover, media sniffing (video/audio/HLS/DASH), batch link collection, popup task panel

### In Progress
- [ ] More private protocols and cloud-drive direct-link parsing

### Planned
- [ ] Further private protocol and cloud-drive direct-link parsing enhancements
- [ ] Mobile support

---

<div align="center">
  The Falcon Team
</div>
