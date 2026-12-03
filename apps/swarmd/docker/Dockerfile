# falcon-relay image: the swarm rendezvous (signaling) server for P2SP and
# device-to-device transfer. Runs the `falcon-swarmd` binary (Qt-free: STL +
# OpenSSL + nlohmann_json), so the runtime layer is a plain Debian slim image;
# only the builder needs the toolchain. Multi-arch: build with docker buildx
# for linux/amd64 + linux/arm64.
#
# DDC-003 status: the encrypted relay-forwarding plane (relay forwards
# ciphertext between two devices) is not wired yet — this image carries the
# rendezvous/signaling face only. Per the DDC design the signaling and the
# encrypted forwarding share a deployment, so this container is the relay
# deployment skeleton: no plaintext-storage volume by design (the relay never
# holds plaintext payloads; session state is memory-only today).
#
# Build (from repo root):
#   docker build -f apps/swarmd/docker/Dockerfile -t falcon-relay:local .
#
# Multi-arch (amd64+arm64) with per-arch arch probe + boot + health smoke:
#   apps/daemon/docker/build_multiarch.sh --flavor relay
#
# Run (Compose example lives at apps/swarmd/docker/docker-compose.yml):
#   docker run -d --name falcon-relay \
#     -p 7800:7800 \
#     -v falcon-relay-config:/config \
#     -e PUID=1000 -e PGID=1000 \
#     falcon-relay:local \
#     --server-token <token>


# ---- builder ----
FROM debian:bookworm-slim AS builder

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build git curl ca-certificates pkg-config \
        libssl-dev libsqlite3-dev libcurl4-openssl-dev nlohmann-json3-dev \
        libexpat1-dev libssh2-1-dev \
    && rm -rf /var/lib/apt/lists/*

COPY . /src
WORKDIR /src

# falcon-swarmd's guard chain (apps/swarmd/CMakeLists.txt) requires the
# falcon_ws_protocol / falcon_daemon_core targets, which only exist with
# FALCON_BUILD_DAEMON=ON — the daemon binary itself is not built here.
# browse_service lives in daemon core and links Falcon::storage, so the
# resource-browser + S3 faces stay on (same as the daemon image); SMB needs a
# source-built libsmb2 and is left off — the relay browses nothing. spdlog is
# optional (find_package QUIET): absent here, the build falls back to basic
# logging and the binary needs no libspdlog/libfmt at runtime.
RUN cmake -B /build \
        -DCMAKE_BUILD_TYPE=Release \
        -DFALCON_BUILD_TESTS=OFF \
        -DFALCON_BUILD_CLI=OFF \
        -DFALCON_BUILD_DESKTOP=OFF \
        -DFALCON_BUILD_DAEMON=ON \
        -DFALCON_BUILD_EXAMPLES=OFF \
        -DFALCON_ENABLE_CLOUD_STORAGE=OFF \
        -DFALCON_ENABLE_RESOURCE_SEARCH=OFF \
        -DFALCON_ENABLE_RESOURCE_BROWSER=ON \
        -DFALCON_ENABLE_STORAGE_S3=ON \
        -DFALCON_ENABLE_STORAGE_SMB=OFF \
        -S . \
    && cmake --build /build --target falcon-swarmd --parallel "$(nproc)"

# ---- runtime ----
# falcon-swarmd's actual DSO closure is libcrypto (OpenSSL 3) plus the base
# image's libz/libzstd — the daemon-core sqlite/curl objects are unreferenced
# and dropped by --as-needed, so libssl3 is the only extra runtime package.
FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates libssl3 \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --create-home --home-dir /config falcon \
    && mkdir -p /config \
    && chown falcon:falcon /config

COPY --from=builder /build/bin/falcon-swarmd /usr/local/bin/falcon-swarmd
COPY apps/swarmd/docker/entrypoint.sh /usr/local/bin/entrypoint.sh
RUN chmod 0755 /usr/local/bin/entrypoint.sh

# Runs as root only to align bind-mount ownership with PUID/PGID, then drops
# privileges via setpriv before exec (see entrypoint.sh). The `falcon` user
# stays as the non-root fallback for `docker run --user falcon` deployments.
WORKDIR /config

# /config carries swarm.json (default lookup $HOME/.config/falcon/swarm.json,
# honored only when present) and an optional pid/log file for daemon mode.
# Deliberately NO downloads/plaintext-storage volume: the relay must never
# hold plaintext payloads (DDC-003 contract).
VOLUME ["/config"]
EXPOSE 7800

# Typical NAS host user; override with PUID/PGID envs to match the host dirs.
ENV PUID=1000 \
    PGID=1000 \
    HOME=/config

# The default swarm bind is 127.0.0.1 (loopback-only, right for bare metal);
# a container must bind the wide interface or published ports never answer.
ENTRYPOINT ["/usr/local/bin/entrypoint.sh", \
            "--swarm-host", "0.0.0.0", \
            "--swarm-port", "7800"]

# Liveness probe for plain `docker run` users; compose overrides with its own
# healthcheck. /dev/tcp is a bash feature — dash (Debian /bin/sh) lacks it,
# so the probe must call bash explicitly (todo NAS-002 convention).
HEALTHCHECK --interval=30s --timeout=5s --retries=3 \
    CMD timeout 2 bash -c 'cat < /dev/null > /dev/tcp/127.0.0.1/7800' || exit 1
