# Release Process

Falcon ships as **rolling nightly builds** driven by GitHub Actions. There is no
CPack, no tag-triggered release workflow, and no formal release pipeline in the
repo — this document describes the pipeline that actually exists
(`.github/workflows/nightly-build.yml`) and the red line that governs when a
formal release may ever happen.

## The red line (read first)

> **Formal releases are only made when the user explicitly says so and provides
> a version number.** No agent may decide a release is "ready". Bumping a version
> number, creating a version tag, or publishing a GitHub Release without the
> user's explicit order is prohibited. Untested binaries must never appear on
> the Releases page.
>
> Rolling **nightly** builds are the normal delivery surface: the `schedule`
> trigger and manual `workflow_dispatch` runs are allowed.

This exists because of a past incident (2026-11, servify): a version was published
with a pile of known bugs, the user deleted the release, and the red line was set.

## Version numbering

Semantic versioning (`MAJOR.MINOR.PATCH`), in principle. **The version truth is
currently split across sources** (documented 2026-12-05, APPIMG-NIGHTLY-001
verification):

| Source | Current value | Used by |
|--------|--------------|---------|
| `libs/core/include/falcon/version.hpp` `FALCON_VERSION_STRING` | 0.1.0 | core library, desktop About/update-check (`update_checker.cpp`), daemon RPC `falcon.daemon.version` |
| root `project(Falcon VERSION ...)` | 0.1.0 | root project scope |
| `apps/cli/CMakeLists.txt` `project(falcon-cli VERSION ...)` → `FALCON_CLI_VERSION` | **0.2.0** | CLI banner (`Falcon CLI v…`), CLI default user-agent, CLI integration tests |
| `apps/daemon/CMakeLists.txt` `project(falcon-daemon VERSION ...)` | **0.2.0** | MCP `serverInfo.version` (single source per its comment), OpenWrt ipk `0.2.0` |

This 0.1.0 / 0.2.0 drift is real and visible in shipped nightlies (the AppImage
CLI reports v0.2.0 while the daemon RPC reports 0.1.0). Unifying these sources
is a version-numbering decision that belongs to the user — do not realign them
silently as part of other work.

The repository contains no CPack configuration and no in-tree packaging
machinery; all packaging happens inside GitHub Actions (below).

### Nightly version scheme

Nightly runs do not touch `version.hpp`. The pipeline derives its own identifiers:

- `version = nightly`
- `display_version = <date> (<short sha>)`

Rolling `nightly` tags are deleted then re-published on every run so the asset
list always reflects the latest build (delete-then-publish, nightly-build.yml).

## The nightly pipeline

`.github/workflows/nightly-build.yml` — triggers: `schedule` (daily) and
`workflow_dispatch`. Jobs (line numbers refer to the file as of 2026-12-05):

| Job | What it builds | Notes |
|-----|----------------|-------|
| `build-nightly` | Linux x86_64 + aarch64 AppImage, macOS arm64 dmg, Windows Inno Setup .exe | Windows installer sets `/DAppVersion=<display_version>` |
| `build-openwrt-ipk` | OpenWrt ipk ×2 (base + NAS node) | |
| `build-nas-image` | NAS image tarball | |
| `build-relay-image` | relay image tarball | |
| `create-nightly-release` | Deletes prior nightly assets, publishes SHA256SUMS + assets | softprops/action-gh-release@v3.0.5 |

Asset list (nightly-build.yml:1004-1021): Linux AppImages (x86_64 / aarch64),
macOS dmg, Windows setup .exe + portable .zip, browser extension (Chromium CRX3
+ Chromium zip + Firefox zip), OpenWrt ipk ×2 arches (falcon + luci-app-falcon +
app-meta-falcon per arch), NAS image tarballs (amd64 / arm64), relay image
tarballs (amd64 / arm64), `SHA256SUMS`.

Platform coverage: Linux x86_64 & aarch64 (AppImage), macOS arm64 (dmg, ad-hoc
signed), Windows x64 (Inno Setup setup.exe + portable zip), Chromium/Firefox
browser extension, OpenWrt, NAS (docker load), relay/signaling (docker load).

## Nightly verification expectations

Before a nightly is published:

- [ ] CI (`cmake-multi-platform.yml`) green on all legs; green fast enough to
      verify tests actually ran (a ~40s green job may only have built).
- [ ] Acceptance for any still-open release item in `todo.md` is satisfied or
      explicitly deferred to a real-device window. Completed implementation
      history belongs in `changelog/`; current capability boundaries belong in
      `README_CURRENT.md`.
- [ ] No new warning spam; full rebuilds when coverage is touched.
- [ ] Windows desktop CI leg stays OFF until an MSVC probe passes (UI sandbox).

## Formal release procedure (only when the user orders it)

When — and only when — the user explicitly says "release" and gives a version
number:

1. Update `libs/core/include/falcon/version.hpp` (single source, above).
2. Land all changes on `main`; wait for CI green.
3. Run the full test matrix locally (`ctest --output-on-failure` on every
   configured build tree you can reach).
4. Re-run `nightly-build.yml` via `workflow_dispatch` as a dry-run to confirm the
   asset pipeline still produces artifacts.
5. **Then** — and only then — create the version tag, the GitHub Release, and
   publish. The human operator performs the tag/release steps; an agent may
   prepare the release notes and version bump, but publishing waits for the
   user's explicit go.
6. Record the release in `changelog/` and update `README.md` / `README.zh.md`
   platform tables if availability changed.

## Rollback plan

Nightly: delete the bad asset(s) / re-run the pipeline — the next run
re-publishes everything.

Formal: if a serious issue is discovered, delete the tag locally and remotely,
delete the GitHub Release in the web UI, and (with the user's order) publish a
fixed patch release.

::: tip Why nightly-only
Rolling nightlies give a continuous delivery surface without any risk of an
unvetted binary being mistaken for a stable release. The Releases page stays
clean, and the red line keeps the decision to ship a version where it belongs:
with the user.
:::
