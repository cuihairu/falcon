# falcon-daemon on NAS systems (Docker)

One container runs the headless `falcon-daemon` (Falcon JSON-RPC +
MCP endpoint) on every mainstream NAS system:

| NAS system | How to install | Notes |
|---|---|---|
| 飞牛 fnOS | Docker app → Compose → paste `docker-compose.yml`; or app store `.fpk` later | fnOS is Debian 12 based; Docker/Compose are first-class |
| 群晖 DSM | Container Manager → Project → paste compose | task-user permissions apply (DSM 7 lower-privilege rules) |
| 威联通 QTS | Container Station → Create Application | same compose |
| Unraid | Docker → Add Container (or CA template later) | map `/mnt/user/downloads` |
| TrueNAS SCALE 24.10+ | Apps → Install via YAML | native Docker Compose backend |
| OpenMediaVault | Compose plugin | plain Debian base |

## Why container-first

The daemon face is Qt-free (STL + OpenSSL + SQLite + curl + nlohmann_json), so
one image covers every NAS CPU family (amd64 + arm64 via buildx) without
native package formats (`.spk`/`.qpkg`/`.fpk`). Native store packages are a
follow-up layer that wraps this same image (fnOS `.fpk` is literally
Docker image + compose + metadata).

## Quick start

```bash
# on the NAS (or a build box), from a falcon checkout:
docker build -f apps/daemon/docker/Dockerfile -t falcon-daemon:local .
echo "FALCON_RPC_SECRET=change-me" > .env
docker compose -f apps/daemon/docker/docker-compose.yml up -d
```

Then point a Falcon JSON-RPC client (or the falcon desktop app's daemon RPC mode) at
`http://<nas-ip>:6800` with `token:change-me`.

## Multi-arch images (amd64 + arm64)

`build_multiarch.sh` builds each architecture with buildx, proves the image
is really the requested arch (`uname -m` inside the image), boots it and
smokes the RPC (`falcon.daemon.version` over JSON-RPC with the secret), then
`docker save`s a tarball for air-gapped installs:

```bash
apps/daemon/docker/build_multiarch.sh [--flavor nas|relay] [output-dir]
# default: nas flavor, build-nas-images/
# --flavor relay builds apps/swarmd/docker/Dockerfile (falcon-relay,
# default output build-relay-images/, smoke probes GET /v1/health)
```

The nightly workflow runs the same script (arm64 under qemu, experimental
leg) and attaches the tarballs to the nightly release. The tarball path is
the install path for NAS boxes without a registry:

```bash
docker load -i falcon-daemon-nightly-amd64.tar
```

Nightly builds also publish the registry image. The amd64 default tag is
ready for ordinary Docker hosts, while architecture-specific tags are
available for explicit pulls:

```bash
docker pull ghcr.io/cuihairu/falcon-daemon:nightly
docker pull ghcr.io/cuihairu/falcon-daemon:nightly-arm64
```

## Security notes

- The RPC port must never be exposed raw to the internet; `--rpc-secret` is
  mandatory in the compose file, and the remote-access story is the existing
  daemon auth (Ed25519 challenge + Bearer), not a port forward.
- Downloads and the task DB are volumes (`./downloads`, `./config`), so
  container upgrades never touch data.

## Roadmap

1. fnOS `.fpk` wrapper (fnpack, `--template docker`) → submit to the community
   store (`conversun/fnos-apps` path) once the image is stable.
2. DSM `.spk` via SynoCommunity if there is demand.
