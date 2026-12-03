#!/usr/bin/env bash
# Build the NAS daemon image for multiple CPU architectures and prove each
# one boots and answers RPC (todo NAS-013 acceptance: amd64 + arm64 images
# start and pass an RPC smoke test).
#
# Per platform:
#   1. docker buildx build --load   (qemu handles the foreign arch)
#   2. arch probe: uname -m inside the image must match the requested arch
#      (catches "single-arch manifest silently served" buildx failures)
#   3. boot + RPC smoke: getGlobalStat over JSON-RPC must answer with a
#      version field, container must still be running
#   4. docker save the image into OUT_DIR for air-gapped installs
#
# Usage (from anywhere; paths resolve relative to this script):
#   apps/daemon/docker/build_multiarch.sh [output-dir]
# Env overrides:
#   FALCON_NAS_IMAGE (default falcon-daemon)
#   FALCON_NAS_TAG   (default multiarch)
#   FALCON_NAS_PLATFORMS (default "linux/amd64 linux/arm64")
#   FALCON_NAS_SMOKE_SECRET (default falconsmoke)
#
# CI note: arm64 runs under qemu — expect the build (not the smoke) to take
# tens of minutes. The nightly workflow mirrors the OpenWrt leg pattern:
# arm64 leg is experimental (continue-on-error).

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../../.." && pwd)"
OUT_DIR="${1:-$ROOT/build-nas-images}"
IMAGE="${FALCON_NAS_IMAGE:-falcon-daemon}"
TAG_BASE="${FALCON_NAS_TAG:-multiarch}"
SECRET="${FALCON_NAS_SMOKE_SECRET:-falconsmoke}"
PLATFORMS="${FALCON_NAS_PLATFORMS:-linux/amd64 linux/arm64}"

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
    # Fixed per-platform ports keep the script deterministic; base 16810
    # sits in the same high range the E2E stacks already use.
    case "$1" in
        linux/amd64) echo 16811 ;;
        linux/arm64) echo 16812 ;;
        *) echo 16813 ;;
    esac
}

expected_arch() {
    case "$1" in
        linux/amd64) echo x86_64 ;;
        linux/arm64) echo aarch64 ;;
        *) return 1 ;;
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
    local name="falcon-nas-smoke-$arch"

    echo "== [$platform] arch probe =="
    # 必须覆盖 ENTRYPOINT：镜像入口是 entrypoint.sh（daemon 参数面），
    # 直接 `run image uname -m` 会把 uname 当 daemon 参数吃掉。
    local got_mach
    got_mach="$(docker run --rm --platform "$platform" \
        --entrypoint /bin/uname "$tag" -m)"
    if [ "$got_mach" != "$want_mach" ]; then
        echo "FAIL: uname -m = $got_mach, expected $want_mach" >&2
        return 1
    fi
    echo "uname -m = $got_mach (OK)"

    echo "== [$platform] boot + RPC smoke (port $port) =="
    docker run -d --platform "$platform" \
        -p "127.0.0.1:$port:6800" --name "$name" \
        "$tag" --rpc-secret "$SECRET" >/dev/null
    SMOKE_CONTAINERS+=("$name")

    local i answered=0
    # 冒烟用 getVersion（getGlobalStat 响应没有 version 字段）。
    for i in $(seq 1 45); do
        if curl -fsS --max-time 5 "http://127.0.0.1:$port/jsonrpc" \
            -d "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"aria2.getVersion\",\"params\":[\"token:$SECRET\"]}" \
            2>/dev/null | grep -q '"version"'; then
            answered=1
            break
        fi
        sleep 2
    done
    if [ "$answered" -ne 1 ]; then
        echo "FAIL: RPC did not answer within 90s" >&2
        docker logs "$name" >&2 || true
        return 1
    fi
    curl -fsS --max-time 5 "http://127.0.0.1:$port/jsonrpc" \
        -d "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"aria2.getVersion\",\"params\":[\"token:$SECRET\"]}"

    local state
    state="$(docker inspect -f '{{.State.Status}}' "$name")"
    if [ "$state" != "running" ]; then
        echo "FAIL: container state = $state after RPC answered" >&2
        return 1
    fi
    echo "container running, RPC OK"

    echo "== [$platform] save tarball =="
    docker save -o "$OUT_DIR/falcon-daemon-$TAG_BASE-$arch.tar" "$tag"
    echo "saved $OUT_DIR/falcon-daemon-$TAG_BASE-$arch.tar"
}

overall=0
for platform in $PLATFORMS; do
    arch="${platform#linux/}"
    echo "=== platform $platform ==="
    docker buildx build --platform "$platform" \
        -f "$SCRIPT_DIR/Dockerfile" \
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
