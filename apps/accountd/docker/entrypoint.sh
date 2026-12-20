#!/bin/sh
set -eu

CONFIG_PATH="${FALCON_ACCOUNTD_CONFIG:-/config/accountd.json}"

# A mounted accountd.json takes precedence and can use RS256 or PostgreSQL.
# The generated first-run config intentionally uses SQLite + HS256 so a fresh
# container can boot without a secret-key volume or a separate database.
if [ ! -s "$CONFIG_PATH" ]; then
    : "${FALCON_JWT_HS256_SECRET:?set FALCON_JWT_HS256_SECRET or mount FALCON_ACCOUNTD_CONFIG}"
    case "$FALCON_JWT_HS256_SECRET" in
        *[!A-Za-z0-9._~-]*)
            echo "FALCON_JWT_HS256_SECRET must contain only URL-safe characters when generating accountd.json" >&2
            exit 2
            ;;
    esac
    if [ "${#FALCON_JWT_HS256_SECRET}" -lt 32 ]; then
        echo "FALCON_JWT_HS256_SECRET must be at least 32 bytes" >&2
        exit 2
    fi
    mkdir -p "$(dirname "$CONFIG_PATH")"
    umask 077
    cat > "$CONFIG_PATH" <<EOF
{
  "listen": "${FALCON_ACCOUNTD_LISTEN:-0.0.0.0:8340}",
  "db": {"url": "${FALCON_ACCOUNTD_DB_URL:-filename=/data/accountd.db}"},
  "jwt": {"algorithm": "hs256", "hs256_secret": "$FALCON_JWT_HS256_SECRET"},
  "registration_open": ${FALCON_ACCOUNTD_REGISTRATION_OPEN:-false}
}
EOF
fi

if [ "$(id -u)" -eq 0 ]; then
    mkdir -p /config /data
    chown -R "$PUID:$PGID" /config /data
    exec setpriv --reuid="$PUID" --regid="$PGID" --clear-groups \
        /usr/local/bin/falcon-accountd --config "$CONFIG_PATH" "$@"
fi

exec /usr/local/bin/falcon-accountd --config "$CONFIG_PATH" "$@"
