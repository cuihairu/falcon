# falcon-relay (swarm rendezvous server) on Docker

One container runs the headless `falcon-swarmd` — the P2SP swarm rendezvous
service (register / heartbeat / query / announce over JSON-RPC + WebSocket,
plus the unauthenticated `GET /v1/health` probe). This is the signaling face
for peer discovery and, with DDC-003, the deployment base for the encrypted
relay-forwarding plane: the DDC design has signaling and encrypted forwarding
share one deployment, so this container is that deployment's skeleton.

**DDC-003 status**: the encrypted forwarding path is not wired yet. Today the
relay sees signed control traffic only, keeps session state in memory, and —
by contract — must never hold plaintext payloads. The image therefore has no
downloads/plaintext-storage volume, only `/config`.

## Quick start

```bash
# from a falcon checkout:
docker build -f apps/swarmd/docker/Dockerfile -t falcon-relay:local .
echo "FALCON_SWARM_SERVER_TOKEN=change-me" > .env
docker compose -f apps/swarmd/docker/docker-compose.yml up -d
```

Health check: `curl http://<host>:7800/v1/health` answers
`{"peers":N,"status":"ok"}` without auth.

### Relay + daemon on one machine

```bash
cat > .env <<'EOF'
FALCON_SWARM_SERVER_TOKEN=relay-token
FALCON_RPC_SECRET=daemon-token
EOF
docker compose -f apps/swarmd/docker/docker-compose.with-daemon.yml up -d
```

## Configuration

CLI flags (compose `command:`) or `/config/.config/falcon/swarm.json`
(the default config lookup `$HOME/.config/falcon/swarm.json` is honored only
when present):

| Flag | Default | Meaning |
|---|---|---|
| `--server-token` | empty = unauthenticated | Bearer gate for RPC + WS — **mandatory for any non-loopback bind** |
| `--group-token` | empty = open | Group admission token restricting which nodes may join |
| `--swarm-port` | 7800 (baked in image) | Listen port |
| `--swarm-host` | 127.0.0.1 → `0.0.0.0` in image | Bind address |
| `--heartbeat-*-s`, `--rate-*-per-min` | see `falcon-swarmd --help` | Session/rate knobs |

Volumes: `./config:/config` (swarm.json, optional pid/log in daemon mode).
Ownership follows `PUID`/`PGID` like the daemon image (entrypoint aligns the
bind mount, then drops privileges via setpriv).

## Multi-arch images (amd64 + arm64)

Same pipeline as the NAS daemon image — `build_multiarch.sh` (shared with
`apps/daemon/docker/`) with `--flavor relay`: per-arch buildx build, arch
probe (`uname -m` inside the image), boot + HTTP smoke (`GET /v1/health`),
then `docker save` tarballs for air-gapped installs:

```bash
apps/daemon/docker/build_multiarch.sh --flavor relay [output-dir]
# default output: build-relay-images/
```

The nightly workflow runs the same script (arm64 under qemu, experimental
leg) and attaches the tarballs to the nightly release:

```bash
docker load -i falcon-relay-nightly-amd64.tar
```

Nightly builds also publish the registry image:

```bash
docker pull ghcr.io/cuihairu/falcon-relay:nightly
docker pull ghcr.io/cuihairu/falcon-relay:nightly-arm64
```

## Security notes

- The swarm port must never run tokenless on a public host; `--server-token`
  is required by the compose file, and `--group-token` additionally gates
  swarm membership.
- Per-IP and per-session rate limits (register/query/announce) are on by
  default; tune via the `--rate-*` flags.
- No plaintext storage face: the container has no downloads volume and the
  rdv server keeps sessions in memory only. The relay-forwarding contract
  (DDC-003) keeps it that way — the relay only ever forwards ciphertext.
