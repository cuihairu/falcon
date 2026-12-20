# falcon-accountd on Docker

`falcon-accountd` is Falcon's Linux account service. It provides the account,
session, device, friend, and sharing-group HTTP API. The image contains the
service only. Download tasks remain in `falcon-daemon`.

## Quick start

```bash
docker run -d --name falcon-accountd \
  -p 8340:8340 \
  -v falcon-accountd-config:/config \
  -v falcon-accountd-data:/data \
  -e FALCON_JWT_HS256_SECRET='replace-with-a-random-url-safe-secret-at-least-32-bytes' \
  falcon-accountd:local
```

Compose users can use `docker-compose.yml` with the same `.env` secret:

```bash
echo "FALCON_JWT_HS256_SECRET=replace-with-a-random-url-safe-secret-at-least-32-bytes" > .env
docker compose -f apps/accountd/docker/docker-compose.yml up -d
```

The first start creates `/config/accountd.json` and `/data/accountd.db`.
Mount an `accountd.json` to use RS256 or PostgreSQL. A mounted configuration
takes precedence over the generated configuration.

The health endpoint is available at `GET /v1/health`. Put TLS and public
exposure behind a reverse proxy. The account service defaults to a closed
registration policy.

## Multi-architecture images

From the repository root:

```bash
apps/daemon/docker/build_multiarch.sh --flavor accountd build-accountd-images
docker load -i build-accountd-images/falcon-accountd-multiarch-amd64.tar
```

The nightly workflow builds amd64 and arm64 images, boots each image, checks
`/v1/health`, attaches the tarballs to the nightly release, and publishes the
images to GitHub Container Registry:

```bash
docker pull ghcr.io/cuihairu/falcon-accountd:nightly
docker pull ghcr.io/cuihairu/falcon-accountd:nightly-arm64
```
