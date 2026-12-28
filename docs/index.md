---
layout: home

hero:
  name: Falcon
  text: A Modern, Cross-Platform C++ Resource Transfer Engine
  tagline: Unified downloading and access for HTTP, FTP, SFTP, WebDAV, object storage, and P2P resources — delivered as a CLI, a daemon, and a desktop app
  image:
    src: /logo.svg
    alt: Falcon logo
  actions:
    - theme: brand
      text: Get Started
      link: /guide/getting-started
    - theme: alt
      text: Project Overview
      link: /guide/

features:
  - title: Multi-Protocol Support
    details: "The transfer core ships with HTTP/HTTPS, FTP, SFTP, WebDAV, Metalink, and BitTorrent enabled by default, plus wrapped-link plugins Thunder, QQ Whirlwind, and FlashGet enabled by default, and optional ED2K and HLS/DASH plugins. The wrapped links decode and delegate to the shared download entry (Thunder download acceptance verified on the CLI, daemon, and desktop entries; QQ Whirlwind and FlashGet verified through the shared entry against a local source)."
  - title: Event-Driven Engine
    details: Built on a C++17 event-driven architecture with multi-threaded chunked downloads, resumable transfers, and configurable concurrency control.
  - title: Multiple Entry Points
    details: The repository contains the core libraries, a CLI, a daemon, a desktop app, and a browser extension, so you can combine them to fit your scenario.
  - title: Extensible by Build
    details: Built-in transfer protocols are compiled into the protocols library and enabled by CMake options. The drives C ABI is a separate plugin boundary; it is not a runtime ABI for transfer protocols.
  - title: Easy to Integrate
    details: The libfalcon core libraries let you reuse the download capability in other C++ projects.
  - title: Open Source
    details: Released under the Apache 2.0 license.
---

The main-view design prototypes (warm console / cold utility) and live desktop
screenshots (download management, completed list, add-download dialog, cloud
storage, settings) rotate automatically — hovering pauses the carousel, and
you can switch with the left/right arrows, the dots, or the keyboard arrow
keys.

<ShowcaseCarousel />

> More UI screenshots (150 in total: 25 screens × three accent themes ×
> light/dark) are available in the repository at
> [docs/design/ui-next/screens/](https://github.com/cuihairu/falcon/tree/main/docs/public/design/ui-next/screens).

## Quick Preview

### Install

```bash
# Build from source
git clone https://github.com/cuihairu/falcon.git
cd falcon
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

The current documentation focuses on building from source; it no longer assumes that Homebrew, APT, or prebuilt installers have been published.

### Basic Usage

```bash
# Download a single file
falcon-cli https://example.com/file.zip

# Multi-threaded download
falcon-cli https://example.com/large.zip -c 5

# Read URLs from a file for batch downloading
falcon-cli -i urls.txt -j 3

# Download through a proxy
falcon-cli https://example.com/file.zip --proxy http://127.0.0.1:7890
```

### C++ API

Link `Falcon::download` and use the default factory. Pass a URL as the first argument.

```cpp
#include <falcon/download.hpp>

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    auto engine = falcon::create_download_engine();
    if (!engine->is_url_supported(argv[1])) return 3;
    auto task = engine->add_task(argv[1]);
    if (!task || !engine->start_task(task->id())) return 4;
    task->wait();
    return task->status() == falcon::TaskStatus::Completed ? 0 : 1;
}
```

## Project structure

```text
Desktop (local), CLI, Daemon
    └── Falcon::download
        └── Falcon::protocols ──→ Falcon::core ──→ Falcon::scheduler
        └──────────────────────→ Falcon::core

Desktop (remote) → RPC client → Daemon → engine / SQLite
Device features  → Falcon::connects
```

[Architecture](./developer/architecture) · [Protocols and build options](./protocols/) · [C++ API](./api/)

## Contributing

Contributions, bug reports, and suggestions are welcome!

- [GitHub Issues](https://github.com/cuihairu/falcon/issues)
- [Contributing Guide](/developer/)

## License

Apache License 2.0
