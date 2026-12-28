<div align="center">

  <img src="./assets/falcon.png" alt="Falcon Logo" width="64" height="64"/>

  # Falcon

<p align="center"><a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache%202.0-blue.svg" alt="License"></a> <a href="https://cuihairu.github.io/falcon/"><img src="https://img.shields.io/badge/docs-online-blue" alt="Docs"></a> <a href="https://github.com/cuihairu/falcon/actions/workflows/cmake-multi-platform.yml"><img src="https://github.com/cuihairu/falcon/actions/workflows/cmake-multi-platform.yml/badge.svg" alt="Build Status"></a> <a href="https://codecov.io/gh/cuihairu/falcon"><img src="https://codecov.io/gh/cuihairu/falcon/branch/main/graph/badge.svg" alt="codecov"></a> <a href="https://github.com/cuihairu/falcon/actions/workflows/nightly-build.yml"><img src="https://github.com/cuihairu/falcon/actions/workflows/nightly-build.yml/badge.svg" alt="Nightly"></a> <a href="https://github.com/cuihairu/falcon"><img src="https://img.shields.io/badge/platform-Linux%20%7C%20macOS%20%7C%20Windows-lightgrey.svg" alt="Platform"></a> <a href="https://isocpp.org/"><img src="https://img.shields.io/badge/C%2B%2B-17-00599C.svg" alt="C++17"></a> <a href="https://doc.qt.io/"><img src="https://img.shields.io/badge/Qt-6.2%2B-41CD52.svg" alt="Qt 6.2+"></a> <a href="https://github.com/cuihairu/falcon/releases"><img src="https://img.shields.io/badge/status-in%20development-orange.svg" alt="Status: in development"></a></p>

</div>

Falcon is a C++17 download engine for desktop apps, command-line jobs and NAS deployments. The Qt desktop app, CLI and daemon use the same embeddable download library. Ordinary downloads require no Falcon account.

[简体中文](README.zh.md) · [User guide](https://cuihairu.github.io/falcon/) · [Architecture](docs/developer/architecture.md) · [Product status](README_CURRENT.md) · [Open work](todo.md) · [Completed work](features.md)

## Choose an entry point

| Goal | Start here |
|---|---|
| Manage local or remote tasks | [Desktop app](apps/desktop/README.md) · [Browser extension](apps/browser_extension/README.md) |
| Automate downloads | [CLI guide](docs/guide/usage.md) · [Build instructions](BUILD.md) |
| Run a background service | [NAS and Docker](apps/daemon/docker/README.md) · [Native JSON-RPC](docs/design/rpc-contracts.md) · [MCP](docs/developer/mcp-server.md) |
| Embed the C++ library | [Library guide](docs/design/download-libraries.zh.md) · [Standalone consumer](libs/download/tests/consumer/) |
| Add optional services | [Device connectivity](libs/connects/) · [Swarm](apps/swarmd/docker/README.md) · [Accounts](apps/accountd/docker/README.md) |

## Current scope and direction

Falcon supports segmented HTTP/HTTPS downloads and resume. Depending on the build, it can also handle FTP, SFTP, WebDAV, BitTorrent and Metalink. ED2K and HLS/DASH are off by default in the root build. Resource browsing, search, device connectivity and self-hosted P2SP depend on the installed components and host configuration.

Our [architecture plan](docs/design/architecture.zh.md) puts task consistency and recovery first. The goal is for Falcon products and third-party apps to share a [configurable public SDK](docs/design/sdk-platform.zh.md). Mobile bindings, background execution on mobile platforms, [media streaming](docs/design/media-streaming.zh.md), [developer tool acceleration](docs/design/developer-acceleration.zh.md) and managed private networks are proposals. The existing C++ factory is available today.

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
(see below). Safari distribution still requires signing and device testing.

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

### Build the CLI

Install the [build dependencies](BUILD.md) and run these commands from the repository root. Look in `build/bin` or its `Release` subdirectory for a multi-config generator. The usage examples assume the executable directory is on PATH.

```sh
cmake -S . -B build -DFALCON_BUILD_DESKTOP=OFF -DFALCON_BUILD_TESTS=OFF
cmake --build build --config Release --target falcon-cli
```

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

## C++ SDK

```cmake
find_package(FalconDownload CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE Falcon::download)
```

```cpp
#include <falcon/download.hpp>

auto engine = falcon::create_download_engine();
```

This example uses the standalone package. With a full installation use `find_package(Falcon CONFIG REQUIRED)`. See the [consumer example](libs/download/tests/consumer/main.cpp) for task creation and result checks.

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
