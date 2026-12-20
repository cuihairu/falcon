#!/usr/bin/env bash
# Build a falcon server image for multiple CPU architectures and prove each
# one boots and answers its service probe.
#
# Flavors (--flavor nas|relay|accountd, default nas):
#   nas   falcon-daemon NAS image  (apps/daemon/docker/Dockerfile)
#         smoke: falcon.daemon.version over JSON-RPC must answer a version field
#         (todo NAS-013 acceptance: amd64 + arm64 images start and pass an
#         RPC smoke test)
#   relay falcon-relay swarm rendezvous image (apps/swarmd/docker/Dockerfile)
#         smoke: GET /v1/health must answer "status":"ok"
#   accountd falcon-accountd account service (apps/accountd/docker/Dockerfile)
#         smoke: GET /v1/health must answer "status":"ok"
#
# Per platform:
#   1. docker buildx build --load   (qemu handles the foreign arch)
#   2. arch probe: uname -m inside the image must match the requested arch
#      (catches "single-arch manifest silently served" buildx failures)
#   3. boot + service smoke: probe must answer, container must still be running
#   4. docker save the image into OUT_DIR for air-gapped installs
#
# Usage (from anywhere; paths resolve relative to this script):
#   apps/daemon/docker/build_multiarch.sh [--flavor nas|relay|accountd] [output-dir]
# Env overrides:
#   FALCON_IMAGE_FLAVOR (default nas; --flavor wins)
#   nas:   FALCON_NAS_IMAGE / FALCON_NAS_TAG / FALCON_NAS_PLATFORMS /
#          FALCON_NAS_SMOKE_SECRET
#   relay: FALCON_RELAY_IMAGE / FALCON_RELAY_TAG / FALCON_RELAY_PLATFORMS /
#          FALCON_RELAY_SMOKE_SECRET
#   accountd: FALCON_ACCOUNTD_IMAGE / FALCON_ACCOUNTD_TAG /
#             FALCON_ACCOUNTD_PLATFORMS / FALCON_ACCOUNTD_SMOKE_SECRET
#   FALCON_PUSH=1 pushes each architecture tag after its smoke test.
#   FALCON_PUSH_PRIMARY=1 also publishes the unqualified flavor tag from the
#   amd64 job, for example ghcr.io/cuihairu/falcon-daemon:nightly.
#
# CI note: arm64 runs under qemu — expect the build (not the smoke) to take
# tens of minutes. The nightly workflow mirrors the OpenWrt leg pattern:
# arm64 leg is experimental (continue-on-error).

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../../.." && pwd)"

# ---- flavor selection + per-flavor configuration ----
FLAVOR="${FALCON_IMAGE_FLAVOR:-nas}"
OUT_DIR_ARG=""
while [ $# -gt 0 ]; do
    case "$1" in
        --flavor)
            [ $# -ge 2 ] || { echo "--flavor needs a value" >&2; exit 2; }
            FLAVOR="$2"; shift 2 ;;
        --flavor=*)
            FLAVOR="${1#--flavor=}"; shift ;;
        *)
            OUT_DIR_ARG="$1"; shift ;;
    esac
done

case "$FLAVOR" in
    nas)
        IMAGE="${FALCON_NAS_IMAGE:-falcon-daemon}"
        TAG_BASE="${FALCON_NAS_TAG:-multiarch}"
        SECRET="${FALCON_NAS_SMOKE_SECRET:-falconsmoke}"
        PLATFORMS="${FALCON_NAS_PLATFORMS:-linux/amd64 linux/arm64}"
        DOCKERFILE="$SCRIPT_DIR/Dockerfile"
        DEFAULT_OUT_DIR="$ROOT/build-nas-images"
        CONTAINER_PORT=6800
        SMOKE_PORT_BASE=16810
        TAR_PREFIX="falcon-daemon"
        SMOKE_NAME_PREFIX="falcon-nas-smoke"
        RUN_ARGS=(--rpc-secret "$SECRET")
        RUN_ENV_ARGS=()
        # 冒烟用 getVersion（getGlobalStat 响应没有 version 字段）。
        SMOKE_GREP='"version"'
        ;;
    relay)
        IMAGE="${FALCON_RELAY_IMAGE:-falcon-relay}"
        TAG_BASE="${FALCON_RELAY_TAG:-multiarch}"
        SECRET="${FALCON_RELAY_SMOKE_SECRET:-falconsmoke}"
        PLATFORMS="${FALCON_RELAY_PLATFORMS:-linux/amd64 linux/arm64}"
        DOCKERFILE="$ROOT/apps/swarmd/docker/Dockerfile"
        DEFAULT_OUT_DIR="$ROOT/build-relay-images"
        CONTAINER_PORT=7800
        SMOKE_PORT_BASE=16820
        TAR_PREFIX="falcon-relay"
        SMOKE_NAME_PREFIX="falcon-relay-smoke"
        # /v1/health 无鉴权，但带上 token 顺带证明 entrypoint 参数透传可用。
        RUN_ARGS=(--server-token "$SECRET")
        RUN_ENV_ARGS=()
        SMOKE_GREP='"status":"ok"'
        ;;
    accountd)
        IMAGE="${FALCON_ACCOUNTD_IMAGE:-falcon-accountd}"
        TAG_BASE="${FALCON_ACCOUNTD_TAG:-multiarch}"
        SECRET="${FALCON_ACCOUNTD_SMOKE_SECRET:-falcon-accountd-smoke-secret-0123456789}"
        PLATFORMS="${FALCON_ACCOUNTD_PLATFORMS:-linux/amd64 linux/arm64}"
        DOCKERFILE="$ROOT/apps/accountd/docker/Dockerfile"
        DEFAULT_OUT_DIR="$ROOT/build-accountd-images"
        CONTAINER_PORT=8340
        SMOKE_PORT_BASE=16830
        TAR_PREFIX="falcon-accountd"
        SMOKE_NAME_PREFIX="falcon-accountd-smoke"
        RUN_ARGS=()
        RUN_ENV_ARGS=(-e "FALCON_JWT_HS256_SECRET=$SECRET")
        SMOKE_GREP='"status":"ok"'
        ;;
    *)
        echo "unknown flavor '$FLAVOR' (expected nas|relay|accountd)" >&2
        exit 2 ;;
esac
OUT_DIR="${OUT_DIR_ARG:-$DEFAULT_OUT_DIR}"

mkdir -p "$OUT_DIR"

# Containers started by the smoke loop; cleaned on exit so a failure does
# not leave qemu guests hogging the port mapping.
SMOKE_CONTAINERS=()
cleanup() {
    local c
    for c in "${SMOKE_CONTAINERS[@]:-}"; do
        [ -n "$c" ] && docker rm -f "$c" >/dev/null 2>&1 || true
    done
}
trap cleanup EXIT

port_for() {
    # Fixed per-platform ports keep the script deterministic; the bases sit
    # in the same high range the E2E stacks already use (nas 1681x,
    # relay 1682x).
    case "$1" in
        linux/amd64) echo $((SMOKE_PORT_BASE + 1)) ;;
        linux/arm64) echo $((SMOKE_PORT_BASE + 2)) ;;
        *) echo $((SMOKE_PORT_BASE + 3)) ;;
    esac
}

expected_arch() {
    case "$1" in
        linux/amd64) echo x86_64 ;;
        linux/arm64) echo aarch64 ;;
        *) return 1 ;;
    esac
}

smoke_request() {
    # Prints the service's answer body on success; the caller greps it
    # against SMOKE_GREP.
    case "$FLAVOR" in
        nas)
            curl -fsS --max-time 5 "http://127.0.0.1:$1/jsonrpc" \
                -d "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"falcon.daemon.version\",\"params\":[\"token:$SECRET\"]}" \
                2>/dev/null
            ;;
        relay)
            curl -fsS --max-time 5 "http://127.0.0.1:$1/v1/health" 2>/dev/null
            ;;
    esac
}

smoke_one() {
    local platform="$1"
    local arch="${platform#linux/}"
    local tag="$IMAGE:$TAG_BASE-$arch"
    local port
    port="$(port_for "$platform")"
    local want_mach
    want_mach="$(expected_arch "$platform")"
    local name="$SMOKE_NAME_PREFIX-$arch"

    echo "== [$platform] arch probe =="
    # 必须覆盖 ENTRYPOINT：镜像入口是 entrypoint.sh（服务参数面），
    # 直接 `run image uname -m` 会把 uname 当服务参数吃掉。
    local got_mach
    got_mach="$(docker run --rm --platform "$platform" \
        --entrypoint /bin/uname "$tag" -m)"
    if [ "$got_mach" != "$want_mach" ]; then
        echo "FAIL: uname -m = $got_mach, expected $want_mach" >&2
        return 1
    fi
    echo "uname -m = $got_mach (OK)"

    echo "== [$platform] boot + service smoke (port $port) =="
    docker run -d --platform "$platform" \
        -p "127.0.0.1:$port:$CONTAINER_PORT" --name "$name" \
        "${RUN_ENV_ARGS[@]}" \
        "$tag" "${RUN_ARGS[@]}" >/dev/null
    SMOKE_CONTAINERS+=("$name")

    local i answered="" resp=""
    for i in $(seq 1 45); do
        resp="$(smoke_request "$port" || true)"
        if [ -n "$resp" ] && printf '%s' "$resp" | grep -q "$SMOKE_GREP"; then
            answered=1
            break
        fi
        sleep 2
    done
    if [ "$answered" -ne 1 ]; then
        echo "FAIL: service did not answer within 90s" >&2
        docker logs "$name" >&2 || true
        return 1
    fi
    echo "$resp"

    local state
    state="$(docker inspect -f '{{.State.Status}}' "$name")"
    if [ "$state" != "running" ]; then
        echo "FAIL: container state = $state after smoke answered" >&2
        return 1
    fi
    echo "container running, smoke OK"

    echo "== [$platform] save tarball =="
    docker save -o "$OUT_DIR/$TAR_PREFIX-$TAG_BASE-$arch.tar" "$tag"
    echo "saved $OUT_DIR/$TAR_PREFIX-$TAG_BASE-$arch.tar"

    if [ "${FALCON_PUSH:-0}" = "1" ]; then
        docker push "$tag"
        if [ "${FALCON_PUSH_PRIMARY:-0}" = "1" ]; then
            docker tag "$tag" "$IMAGE:$TAG_BASE"
            docker push "$IMAGE:$TAG_BASE"
        fi
    fi
}

overall=0
for platform in $PLATFORMS; do
    arch="${platform#linux/}"
    echo "=== platform $platform ==="
    docker buildx build --platform "$platform" \
        -f "$DOCKERFILE" \
        -t "$IMAGE:$TAG_BASE-$arch" \
        --load "$ROOT"
    if smoke_one "$platform"; then
        echo "=== $platform OK ==="
    else
        echo "=== $platform FAILED ===" >&2
        overall=1
    fi
done

exit "$overall"
