#!/bin/bash
# Shared DMG creation entry (DMG-002): used by scripts/package-macos.sh and
# the CI macOS packaging step, so local and CI builds produce the same
# volume layout instead of diverging between bare hdiutil and create-dmg.
#
# Usage: make-dmg.sh <app_bundle_dir> <output_dmg> [volume_name]
#
# create-dmg is preferred (window layout + Applications drop link). When it
# is unavailable, an hdiutil staging dir reproduces the same content layout
# (the app plus an Applications symlink). In both modes a missing output is
# an error (DMG-003); a nonzero exit with a produced file degrades to a
# warning because create-dmg sometimes reports failure after producing the
# image.

set -e

if [[ $# -lt 2 ]]; then
    echo "usage: $0 <app_bundle_dir> <output_dmg> [volume_name]" >&2
    exit 2
fi

APP_BUNDLE="$1"
OUT_DMG="$2"
VOLUME_NAME="${3:-Falcon Desktop}"

if [[ ! -d "$APP_BUNDLE" ]]; then
    echo "ERROR: app bundle not found: $APP_BUNDLE" >&2
    exit 1
fi

APP_BASE="$(basename "$APP_BUNDLE")"
BACKGROUND_IMG=""
if [[ -n "${FALCON_DMG_BACKGROUND:-}" && -f "${FALCON_DMG_BACKGROUND}" ]]; then
    BACKGROUND_IMG="$FALCON_DMG_BACKGROUND"
fi
VOLUME_ICON=""
if [[ -n "${FALCON_DMG_VOLICON:-}" && -f "${FALCON_DMG_VOLICON}" ]]; then
    VOLUME_ICON="$FALCON_DMG_VOLICON"
fi

# Never mistake a stale same-named image for a fresh product (DMG-003).
rm -f "$OUT_DMG"

RC=0
if command -v create-dmg >/dev/null 2>&1; then
    ARGS=(
        --volname "$VOLUME_NAME"
        --window-pos 200 120
        --window-size 600 400
        --icon-size 100
        --app-drop-link 450 185
        --icon "$APP_BASE" 150 185
        --hide-extension "$APP_BASE"
    )
    if [[ -n "$BACKGROUND_IMG" ]]; then
        ARGS+=(--background "$BACKGROUND_IMG")
    fi
    if [[ -n "$VOLUME_ICON" ]]; then
        ARGS+=(--volicon "$VOLUME_ICON")
    fi
    create-dmg "${ARGS[@]}" "$OUT_DMG" "$APP_BUNDLE" || RC=$?
else
    # hdiutil fallback: stage the same content layout (app + Applications link).
    STAGE_DIR="$(mktemp -d /tmp/falcon-dmg-stage.XXXXXX)"
    trap 'rm -rf "$STAGE_DIR"' EXIT
    cp -R "$APP_BUNDLE" "$STAGE_DIR/"
    ln -s /Applications "$STAGE_DIR/Applications"
    hdiutil create -volname "$VOLUME_NAME" \
        -srcfolder "$STAGE_DIR" \
        -ov -format UDZO \
        -imagekey zlib-level=9 \
        "$OUT_DMG" || RC=$?
fi

if [[ ! -f "$OUT_DMG" ]]; then
    echo "ERROR: DMG not produced: $OUT_DMG (rc=$RC)" >&2
    exit 1
fi
if [[ $RC -ne 0 ]]; then
    echo "WARN: DMG creator exited $RC but $OUT_DMG exists; using it" >&2
fi

echo "$OUT_DMG"
