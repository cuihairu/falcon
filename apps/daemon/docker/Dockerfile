# falcon-daemon headless image for NAS systems (fnOS/DSM/QTS/Unraid/TrueNAS/OMV).
# The daemon is Qt-free (STL + OpenSSL + SQLite + nlohmann_json + curl), so the
# runtime layer is a plain Debian slim image; only the builder needs the
# toolchain. Multi-arch: build with docker buildx for linux/amd64 + linux/arm64
# (both are common NAS CPU families).
#
# Build (from repo root):
#   docker build -f apps/daemon/docker/Dockerfile -t cuihairu/falcon-daemon:nightly .
#
# Multi-arch (amd64+arm64) with per-arch arch probe + boot + RPC smoke:
#   apps/daemon/docker/build_multiarch.sh
#
# Run (NAS Compose example lives at apps/daemon/docker/docker-compose.yml):
#   docker run -d --name falcon-daemon \
#     -p 6800:6800 \
#     -v falcon-config:/config -v falcon-downloads:/downloads \
#     -e PUID=1000 -e PGID=1000 \
#     cuihairu/falcon-daemon:nightly
# (RPC flags are baked into the entrypoint; append --rpc-secret <token> to
# the command line to gate non-loopback access.)


# ---- builder ----
FROM debian:bookworm-slim AS builder

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build git curl ca-certificates pkg-config \
        libssl-dev libsqlite3-dev libcurl4-openssl-dev nlohmann-json3-dev \
        libexpat1-dev libssh2-1-dev \
    && rm -rf /var/lib/apt/lists/*

# libsmb2 (SMB browser, todo NAS-006): bookworm ships no package, build it
# from the pinned upstream tag. Static + PIC so it links into the PIE daemon
# binary and the runtime layer needs nothing extra; krb5 disabled (NTLM only,
# the NAS auth path) keeps the library dependency-free.
ARG LIBSMB2_VERSION=6.0.0
RUN curl -fsSL \
        "https://github.com/sahlberg/libsmb2/archive/refs/tags/v${LIBSMB2_VERSION}.tar.gz" \
        -o /tmp/libsmb2.tar.gz \
    && tar -xzf /tmp/libsmb2.tar.gz -C /tmp \
    && cmake -S "/tmp/libsmb2-${LIBSMB2_VERSION}" -B /tmp/libsmb2-build \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_SHARED_LIBS=OFF \
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
        -DCMAKE_DISABLE_FIND_PACKAGE_LibKrb5=ON \
    && cmake --build /tmp/libsmb2-build --parallel "$(nproc)" \
    && cmake --install /tmp/libsmb2-build \
    && rm -rf /tmp/libsmb2*

COPY . /src
WORKDIR /src

# Headless daemon only: tests/desktop/examples off. Resource browser stays ON
# (todo NAS-011: the Web console browses configured storages + download dir);
# only the storage faces the daemon needs are compiled (webdav + s3 + sftp +
# smb; the crypto-browser providers oss/cos/kodo/upyun stay off to keep the
# image lean). PKG_CONFIG_PATH exposes the source-built libsmb2.pc.
RUN PKG_CONFIG_PATH=/usr/local/lib/pkgconfig \
    cmake -B /build \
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
        -DFALCON_ENABLE_STORAGE_SMB=ON \
        -S . \
    && cmake --build /build --target falcon-daemon --parallel "$(nproc)"

# ---- runtime ----
FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates libssl3 libsqlite3-0 libcurl4 libexpat1 libssh2-1 \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --create-home --home-dir /config falcon \
    && mkdir -p /config /downloads \
    && chown falcon:falcon /config /downloads

COPY --from=builder /build/bin/falcon-daemon /usr/local/bin/falcon-daemon
COPY apps/daemon/docker/entrypoint.sh /usr/local/bin/entrypoint.sh
RUN chmod 0755 /usr/local/bin/entrypoint.sh

# Runs as root only to align bind-mount ownership with PUID/PGID, then drops
# privileges via setpriv before exec (see entrypoint.sh). The `falcon` user
# stays as the non-root fallback for `docker run --user falcon` deployments.
WORKDIR /config

# aria2-compatible JSON-RPC (the NAS integration surface) + task db live under
# the /config volume; downloads under /downloads.
VOLUME ["/config", "/downloads"]
EXPOSE 6800

# Typical NAS host user; override with PUID/PGID envs to match the host dirs.
# HOME pins the default config lookup (~/.config/falcon/daemon.json) inside
# the /config volume, so a config file dropped there is honored (aria2
# semantics: only loaded when present) without an explicit --conf-path.
ENV PUID=1000 \
    PGID=1000 \
    HOME=/config

ENTRYPOINT ["/usr/local/bin/entrypoint.sh", \
            "--task-db", "/config/tasks.db", \
            "--working-dir", "/downloads", \
            "--enable-rpc", \
            "--rpc-listen-host", "0.0.0.0", \
            "--rpc-listen-port", "6800"]

# RPC port liveness for plain `docker run` users (compose overrides with its
# own healthcheck). /dev/tcp is a bash feature — dash (Debian /bin/sh) lacks
# it, so the probe must call bash explicitly (todo NAS-002).
HEALTHCHECK --interval=30s --timeout=5s --retries=3 \
    CMD timeout 2 bash -c 'cat < /dev/null > /dev/tcp/127.0.0.1/6800' || exit 1
