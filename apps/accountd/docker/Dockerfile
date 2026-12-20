# falcon-accountd account service image.
#
# The account service is Linux-only and uses Drogon for HTTP, SQLite for the
# default self-hosted database, and OpenSSL for JWT/device signatures. The
# image keeps the build toolchain in a separate stage and runs the service as a
# configurable non-root UID in the runtime stage.

FROM debian:bookworm-slim AS builder

ARG DROGON_VERSION=1.9.11

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build git curl ca-certificates pkg-config \
        libssl-dev libsqlite3-dev libcurl4-openssl-dev nlohmann-json3-dev \
        libjsoncpp-dev uuid-dev zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*

# Debian bookworm does not provide the Drogon development package used by the
# account service. Pin and install the same SQLite-enabled source release as
# the Linux CI build so the image and CI accountd target share one API.
RUN git clone --depth 1 --branch "v${DROGON_VERSION}" \
        --recurse-submodules --shallow-submodules \
        https://github.com/drogonframework/drogon.git /tmp/drogon \
    && cmake -S /tmp/drogon -B /tmp/drogon-build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_SHARED_LIBS=OFF \
        -DBUILD_SQLITE3=ON \
        -DBUILD_POSTGRESQL=OFF \
        -DBUILD_MYSQL=OFF \
        -DBUILD_REDIS=OFF \
        -DBUILD_EXAMPLES=OFF \
        -DBUILD_CTL=OFF \
        -DBUILD_TESTING=OFF \
        -DCMAKE_INSTALL_PREFIX=/opt/drogon \
    && cmake --build /tmp/drogon-build --parallel "$(nproc)" \
    && cmake --install /tmp/drogon-build \
    && rm -rf /tmp/drogon /tmp/drogon-build

COPY . /src
WORKDIR /src

# Accountd has no Qt, daemon, swarm, download protocol, or storage runtime
# dependency. Keeping those options off makes this image independent from the
# transfer server images and avoids pulling the desktop/server feature graph.
RUN cmake -S . -B /build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_PREFIX_PATH=/opt/drogon \
        -DFALCON_BUILD_TESTS=OFF \
        -DFALCON_BUILD_EXAMPLES=OFF \
        -DFALCON_BUILD_CLI=OFF \
        -DFALCON_BUILD_DAEMON=OFF \
        -DFALCON_BUILD_SWARMD=OFF \
        -DFALCON_BUILD_ACCOUNTD=ON \
        -DFALCON_BUILD_DESKTOP=OFF \
        -DFALCON_ENABLE_HTTP=OFF \
        -DFALCON_ENABLE_FTP=OFF \
        -DFALCON_ENABLE_BITTORRENT=OFF \
        -DFALCON_ENABLE_SFTP=OFF \
        -DFALCON_ENABLE_WEBDAV=OFF \
        -DFALCON_ENABLE_METALINK=OFF \
        -DFALCON_ENABLE_NAT=OFF \
        -DFALCON_ENABLE_PROTOCOLS_NET=OFF \
        -DFALCON_ENABLE_RESOURCE_BROWSER=OFF \
        -DFALCON_ENABLE_CLOUD_STORAGE=OFF \
        -DFALCON_ENABLE_RESOURCE_SEARCH=OFF \
        -DFALCON_ENABLE_CONFIG_MANAGER=OFF \
    && cmake --build /build --target falcon-accountd --parallel "$(nproc)" \
    && test -x /build/bin/falcon-accountd

FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates curl libssl3 libsqlite3-0 libcurl4 libjsoncpp25 \
        libuuid1 libstdc++6 util-linux \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --create-home --home-dir /config falcon \
    && mkdir -p /config /data \
    && chown falcon:falcon /config /data

COPY --from=builder /build/bin/falcon-accountd /usr/local/bin/falcon-accountd
COPY apps/accountd/docker/entrypoint.sh /usr/local/bin/entrypoint.sh
RUN chmod 0755 /usr/local/bin/entrypoint.sh

WORKDIR /config
VOLUME ["/config", "/data"]
EXPOSE 8340

ENV PUID=1000 \
    PGID=1000 \
    HOME=/config

ENTRYPOINT ["/usr/local/bin/entrypoint.sh"]

HEALTHCHECK --interval=30s --timeout=5s --retries=3 \
    CMD curl -fsS --max-time 2 http://127.0.0.1:8340/v1/health >/dev/null || exit 1
