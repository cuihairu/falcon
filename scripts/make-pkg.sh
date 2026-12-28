#!/bin/bash
# Build the versioned macOS PKG installer (MACPKG-001~005).
#
# Components (MACPKG-002): the desktop app is always installed; the CLI
# (falcon-cli) and the daemon (falcon-daemon) are optional choices in the
# distribution UI. Resources (MACPKG-003): welcome/license/conclusion pages
# in English and Simplified Chinese live in packaging/macos/pkg-resources/.
#
# Usage: make-pkg.sh --version <display_version> --pkg-version <numeric>
#                    --stage <staged_dir> --out <out_dir>
#         [--sign-identity "Developer ID Installer: ..."] [--notary-profile P]
#
# --stage expects:  falcon-desktop.app/  falcon-cli  falcon-daemon
# Signing and notarization (MACPKG-004/005) are opt-in for local builds;
# release CI passes both and fails when they are absent (same policy as the
# app-bundle signing, MACAPP-003).

set -e

VERSION=""
PKG_VERSION=""
STAGE=""
OUT_DIR=""
SIGN_IDENTITY=""
NOTARY_PROFILE=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --version) VERSION="$2"; shift 2;;
        --pkg-version) PKG_VERSION="$2"; shift 2;;
        --stage) STAGE="$2"; shift 2;;
        --out) OUT_DIR="$2"; shift 2;;
        --sign-identity) SIGN_IDENTITY="$2"; shift 2;;
        --notary-profile) NOTARY_PROFILE="$2"; shift 2;;
        *) echo "unknown argument: $1" >&2; exit 2;;
    esac
done

[[ -n "$VERSION" && -n "$PKG_VERSION" && -n "$STAGE" && -n "$OUT_DIR" ]] || {
    echo "usage: make-pkg.sh --version V --pkg-version N --stage DIR --out DIR" \
         "[--sign-identity ID] [--notary-profile P]" >&2
    exit 2
}

for cmd in pkgbuild productbuild pkgutil; do
    command -v "$cmd" >/dev/null 2>&1 || {
        echo "ERROR: $cmd not found (requires macOS)" >&2; exit 1; }
done

APP_BUNDLE="$STAGE/falcon-desktop.app"
CLI_BIN="$STAGE/falcon-cli"
DAEMON_BIN="$STAGE/falcon-daemon"
for f in "$APP_BUNDLE" "$CLI_BIN" "$DAEMON_BIN"; do
    [[ -e "$f" ]] || { echo "ERROR: staged payload missing: $f" >&2; exit 1; }
done

if [[ ! "$PKG_VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ ]]; then
    echo "ERROR: --pkg-version must be numeric major.minor.build" >&2
    exit 1
fi

WORK="$(mktemp -d /tmp/falcon-pkg.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
RESOURCES="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/../packaging/macos/pkg-resources"
[[ -d "$RESOURCES" ]] || { echo "ERROR: pkg-resources missing: $RESOURCES" >&2; exit 1; }

# ---------------------------------------------------------------------------
# Component packages
# ---------------------------------------------------------------------------
# The app gets its own payload root too: pkgbuild's --filter is an EXCLUDE
# filter, so a regex meant to drop the sibling binaries (MACPKG-002) also
# removed *.app from the BOM. pkgbuild then cannot resolve the component
# plist's RootRelativeBundlePath against an empty BOM and fails with the
# opaque "Can't find . in bom file". Staging the app alone keeps the
# component intact and needs no filter at all.
DESKTOP_ROOT="$WORK/desktop-root"; mkdir -p "$DESKTOP_ROOT"
cp -R "$APP_BUNDLE" "$DESKTOP_ROOT/falcon-desktop.app"
echo ">>> component: desktop app"
pkgbuild --root "$DESKTOP_ROOT" \
    --install-location "/Applications" \
    --component-plist "$RESOURCES/desktop-component.plist" \
    --identifier io.github.cuihairu.falcon.desktop \
    --version "$PKG_VERSION" \
    "$WORK/desktop.pkg"

# CLI and daemon each get their own payload root so they can be toggled
# independently in the installer UI (MACPKG-002).
CLI_ROOT="$WORK/cli-root"; mkdir -p "$CLI_ROOT/usr/local/bin"
cp "$CLI_BIN" "$CLI_ROOT/usr/local/bin/falcon-cli"
echo ">>> component: CLI (optional)"
pkgbuild --root "$CLI_ROOT" \
    --install-location "/" \
    --identifier io.github.cuihairu.falcon.cli \
    --version "$PKG_VERSION" \
    "$WORK/cli.pkg"

DAEMON_ROOT="$WORK/daemon-root"; mkdir -p "$DAEMON_ROOT/usr/local/bin"
cp "$DAEMON_BIN" "$DAEMON_ROOT/usr/local/bin/falcon-daemon"
echo ">>> component: daemon (optional)"
pkgbuild --root "$DAEMON_ROOT" \
    --install-location "/" \
    --identifier io.github.cuihairu.falcon.daemon \
    --version "$PKG_VERSION" \
    "$WORK/daemon.pkg"

# ---------------------------------------------------------------------------
# Payload sanity check: a component whose content was filtered/omitted from the
# BOM only surfaces as an opaque pkgbuild error, so verify what actually landed.
# ---------------------------------------------------------------------------
echo ">>> verify component payloads"
verify_payload() {
  local pkg="$1" needle="$2" files
  files="$(pkgutil --payload-files "$pkg" 2>/dev/null)" || {
    echo "ERROR: cannot list payload of $(basename "$pkg")" >&2
    exit 1
  }
  [[ -n "$files" ]] || {
    echo "ERROR: $(basename "$pkg") has an empty payload (BOM missing $needle)" >&2
    exit 1
  }
  grep -q "$needle" <<<"$files" || {
    echo "ERROR: $(basename "$pkg") payload does not contain $needle" >&2
    exit 1
  }
  echo "    $(basename "$pkg"): $(grep -c . <<<"$files") entries, $needle present"
}

verify_payload "$WORK/desktop.pkg" 'falcon-desktop\.app/Contents/Info\.plist'
verify_payload "$WORK/cli.pkg" 'falcon-cli$'
verify_payload "$WORK/daemon.pkg" 'falcon-daemon$'

# ---------------------------------------------------------------------------
# Distribution definition: desktop always on, CLI/daemon as choices
# ---------------------------------------------------------------------------
cat > "$WORK/distribution.xml" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<installer-gui-script minSpecVersion="2">
    <title>Falcon Desktop</title>
    <license file="license.html" mime-type="text/html"/>
    <welcome file="welcome.html" mime-type="text/html"/>
    <conclusion file="conclusion.html" mime-type="text/html"/>
    <options customize="allow" require-scripts="false" hostArchitectures="arm64,x86_64"/>
    <choices-outline>
        <line choice="desktop"/>
        <line choice="cli"/>
        <line choice="daemon"/>
    </choices-outline>
    <choice id="desktop" title="Falcon Desktop" enabled="false" selected="true">
        <pkg-ref id="io.github.cuihairu.falcon.desktop"/>
    </choice>
    <choice id="cli" title="falcon-cli (command line)" selected="true">
        <pkg-ref id="io.github.cuihairu.falcon.cli"/>
    </choice>
    <choice id="daemon" title="falcon-daemon (background service)" selected="false">
        <pkg-ref id="io.github.cuihairu.falcon.daemon"/>
    </choice>
    <pkg-ref id="io.github.cuihairu.falcon.desktop" version="$PKG_VERSION">desktop.pkg</pkg-ref>
    <pkg-ref id="io.github.cuihairu.falcon.cli" version="$PKG_VERSION">cli.pkg</pkg-ref>
    <pkg-ref id="io.github.cuihairu.falcon.daemon" version="$PKG_VERSION">daemon.pkg</pkg-ref>
</installer-gui-script>
EOF

mkdir -p "$OUT_DIR"
OUT_PKG="$OUT_DIR/falcon-desktop-${VERSION}.pkg"

BUILD_ARGS=(
    --distribution "$WORK/distribution.xml"
    --package-path "$WORK"
    --resources "$RESOURCES"
    --version "$PKG_VERSION"
)
if [[ -n "$SIGN_IDENTITY" ]]; then
    BUILD_ARGS+=(--sign "$SIGN_IDENTITY" --timestamp)
    echo ">>> signing with: $SIGN_IDENTITY"
fi
productbuild "${BUILD_ARGS[@]}" "$OUT_PKG"

# The merged installer must actually carry the app payload: a dropped
# component would otherwise install cleanly but silently ship nothing.
verify_payload "$OUT_PKG" 'falcon-desktop\.app/Contents/Info\.plist'
if [[ -n "$SIGN_IDENTITY" ]]; then
    echo ">>> verifying installer signature"
    pkgutil --check-signature "$OUT_PKG"
fi

if [[ -n "$NOTARY_PROFILE" ]]; then
    echo ">>> notarizing"
    xcrun notarytool submit "$OUT_PKG" \
        --keychain-profile "$NOTARY_PROFILE" --wait
    xcrun stapler staple "$OUT_PKG"
    xcrun stapler validate "$OUT_PKG"
fi

echo "$OUT_PKG"
