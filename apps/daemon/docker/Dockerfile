# falcon-daemon headless image for NAS systems (fnOS/DSM/QTS/Unraid/TrueNAS/OMV).
# The daemon is Qt-free (STL + OpenSSL + SQLite + nlohmann_json + curl), so the
# runtime layer is a plain Debian slim image; only the builder needs the
# toolchain. Multi-arch: build with docker buildx for linux/amd64 + linux/arm64
# (both are common NAS CPU families).
#
# Build (from repo root):
#   docker build -f apps/daemon/docker/Dockerfile -t cuihairu/falcon-daemon:nightly .
#
# Run (NAS Compose example lives at apps/daemon/docker/docker-compose.yml):
#   docker run -d --name falcon-daemon \
#     -p 6800:6800 \
#     -v falcon-config:/config -v falcon-downloads:/downloads \
#     cuihairu/falcon-daemon:nightly \
#     --enable-rpc --rpc-listen-host 0.0.0.0 --rpc-secret <token>

# ---- builder ----
FROM debian:bookworm-slim AS builder

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build git ca-certificates \
        libssl-dev libsqlite3-dev libcurl4-openssl-dev nlohmann-json3-dev \
        libexpat1-dev \
    && rm -rf /var/lib/apt/lists/*

COPY . /src
WORKDIR /src

# Headless daemon only: tests/desktop/examples off; plugins off (the NAS image
# ships the daemon face; plugin .so packaging into the image is a follow-up).
RUN cmake -B /build \
        -DCMAKE_BUILD_TYPE=Release \
        -DFALCON_BUILD_TESTS=OFF \
        -DFALCON_BUILD_CLI=OFF \
        -DFALCON_BUILD_DESKTOP=OFF \
        -DFALCON_BUILD_DAEMON=ON \
        -DFALCON_BUILD_EXAMPLES=OFF \
        -DFALCON_ENABLE_CLOUD_STORAGE=OFF \
        -DFALCON_ENABLE_RESOURCE_SEARCH=OFF \
        -DFALCON_ENABLE_RESOURCE_BROWSER=OFF \
        -S . \
    && cmake --build /build --target falcon-daemon --parallel "$(nproc)"

# ---- runtime ----
FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates libssl3 libsqlite3-0 libcurl4 libexpat1 \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --create-home --home-dir /config falcon \
    && mkdir -p /config /downloads \
    && chown falcon:falcon /config /downloads

COPY --from=builder /build/bin/falcon-daemon /usr/local/bin/falcon-daemon

USER falcon
WORKDIR /config

# aria2-compatible JSON-RPC (the NAS integration surface) + task db live under
# the /config volume; downloads under /downloads.
VOLUME ["/config", "/downloads"]
EXPOSE 6800

ENTRYPOINT ["/usr/local/bin/falcon-daemon", \
            "--no-conf", \
            "--task-db", "/config/tasks.db", \
            "--enable-rpc", \
            "--rpc-listen-host", "0.0.0.0", \
            "--rpc-listen-port", "6800"]
