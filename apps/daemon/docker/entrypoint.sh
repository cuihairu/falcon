#!/bin/sh
# falcon-daemon image entrypoint.
#
# NAS volumes are host bind mounts owned by whatever uid the host user has.
# The image's built-in `falcon` user (999) cannot write them, which silently
# broke task persistence (tasks.db never created) and downloads (todo NAS-003).
# Standard NAS-image contract instead: start as root, align volume ownership
# with PUID/PGID (defaults match a typical host user 1000), then drop
# privileges via setpriv before exec'ing the daemon. Running the container
# with an explicit non-root `user:` skips the alignment and execs directly.
set -e

if [ "$(id -u)" = "0" ]; then
    PUID="${PUID:-1000}"
    PGID="${PGID:-1000}"
    chown -R "$PUID:$PGID" /config /downloads
    # --clear-groups (numeric-safe), not --init-groups: PUID may not resolve
    # to a named user inside the image's /etc/passwd
    exec setpriv --reuid "$PUID" --regid "$PGID" --clear-groups \
        /usr/local/bin/falcon-daemon "$@"
fi

exec /usr/local/bin/falcon-daemon "$@"
