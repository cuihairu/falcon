#!/usr/bin/env python3
"""SDK-009: preset build combinations and actual compiled-module manifests.

Generates a JSON manifest describing what a given Ninja build actually compiled
(Falcon static libraries and their object files) and what the standalone
consumer actually links, plus the CMake cache option values that produced it.

Usage:
  python3 scripts/generate_sdk_build_manifest.py --self-test
  python3 scripts/generate_sdk_build_manifest.py --repo <root> --check-presets
  python3 scripts/generate_sdk_build_manifest.py --build <build-dir> \
      [--consumer-build <dir>] [--preset sdk-lite] [--output <manifest.json>]
"""
import argparse
import json
import re
import sys
from pathlib import Path

from verify_sdk_build_trimming import SDK_LIBS, check_ninja, parse_sdk_objects

SCHEMA_VERSION = 1
REQUIRED_PRESETS = ("sdk-lite", "sdk-extended", "sdk-full")
LITE_OFF_OPTIONS = (
    "FALCON_BUILD_DAEMON", "FALCON_BUILD_DESKTOP", "FALCON_BUILD_CLI",
    "FALCON_ENABLE_FTP", "FALCON_ENABLE_BITTORRENT", "FALCON_ENABLE_SFTP",
    "FALCON_ENABLE_WEBDAV", "FALCON_ENABLE_METALINK", "FALCON_ENABLE_HLS",
    "FALCON_ENABLE_RESOURCE_BROWSER", "FALCON_ENABLE_CLOUD_STORAGE",
    "FALCON_ENABLE_CONFIG_MANAGER",
)
REQUIRED_MANIFEST_KEYS = ("schema_version", "preset", "options", "libraries",
                          "link_closure", "trimming_check")


def check_presets(presets_text: str) -> list[str]:
    errors: list[str] = []
    try:
        data = json.loads(presets_text)
    except json.JSONDecodeError as e:
        return [f"invalid CMakePresets.json: {e}"]
    by_name = {p.get("name"): p for p in data.get("configurePresets", [])}
    for name in REQUIRED_PRESETS:
        if name not in by_name:
            errors.append(f"missing SDK configure preset: {name}")
    lite = by_name.get("sdk-lite", {})
    lite_vars = lite.get("cacheVariables", {})
    if lite_vars.get("FALCON_ENABLE_HTTP") != "ON":
        errors.append("sdk-lite must enable FALCON_ENABLE_HTTP")
    for opt in LITE_OFF_OPTIONS:
        if lite_vars.get(opt) != "OFF":
            errors.append(f"sdk-lite must disable {opt}")
    extended = by_name.get("sdk-extended", {})
    if extended.get("inherits") != "sdk-lite":
        errors.append("sdk-extended should inherit sdk-lite")
    return errors


def parse_cache_options(cache_text: str) -> dict[str, str]:
    options: dict[str, str] = {}
    for line in cache_text.splitlines():
        m = re.match(r"^(FALCON_[A-Z0-9_]+):(?:BOOL|STRING|UNINITIALIZED)=(.*)$", line)
        if m:
            options[m.group(1)] = m.group(2)
    return dict(sorted(options.items()))


def build_manifest(build_dir: Path, consumer_build: Path | None = None,
                   preset: str | None = None) -> tuple[dict, list[str]]:
    ninja = build_dir / "build.ninja"
    cache = build_dir / "CMakeCache.txt"
    if not ninja.is_file() or not cache.is_file():
        return {}, [f"missing build.ninja or CMakeCache.txt in {build_dir}"]
    ninja_text = ninja.read_text(encoding="utf-8", errors="replace")
    errors = check_ninja(ninja_text)
    objects = parse_sdk_objects(ninja_text)
    libraries = {
        lib: {"object_count": len(objects[lib]), "objects": objects[lib]}
        for lib in SDK_LIBS if lib in objects
    }
    closure: list[str] = []
    if consumer_build:
        path = consumer_build / "sdk_link_closure.txt"
        if path.is_file():
            closure = [line.strip() for line in path.read_text(encoding="utf-8").splitlines()
                       if line.strip()]
        else:
            errors.append(f"missing {path}")
    manifest = {
        "schema_version": SCHEMA_VERSION,
        "preset": preset or "custom",
        "options": parse_cache_options(cache.read_text(encoding="utf-8", errors="replace")),
        "libraries": libraries,
        "link_closure": closure,
        "trimming_check": "clean" if not errors else "failed",
    }
    return manifest, errors


def check_manifest_schema(manifest: dict) -> list[str]:
    errors = []
    for key in REQUIRED_MANIFEST_KEYS:
        if key not in manifest:
            errors.append(f"manifest missing key: {key}")
    if manifest.get("schema_version") != SCHEMA_VERSION:
        errors.append("manifest schema_version mismatch")
    if not isinstance(manifest.get("libraries"), dict) or not manifest["libraries"]:
        errors.append("manifest libraries must be a non-empty object")
    if not isinstance(manifest.get("link_closure"), list):
        errors.append("manifest link_closure must be a list")
    return errors


def self_test() -> int:
    good_presets = json.dumps({
        "version": 3,
        "configurePresets": [
            {"name": "sdk-lite", "cacheVariables": {
                "FALCON_ENABLE_HTTP": "ON", **{opt: "OFF" for opt in LITE_OFF_OPTIONS}}},
            {"name": "sdk-extended", "inherits": "sdk-lite", "cacheVariables": {}},
            {"name": "sdk-full", "cacheVariables": {}},
        ]})
    if check_presets(good_presets):
        print("SDK-009 selftest allow (presets) failed", file=sys.stderr)
        return 1
    bad_presets = {
        "Qt/daemon on": good_presets.replace('"FALCON_BUILD_DAEMON": "OFF"',
                                             '"FALCON_BUILD_DAEMON": "ON"'),
        "HTTP off": good_presets.replace('"FALCON_ENABLE_HTTP": "ON"',
                                         '"FALCON_ENABLE_HTTP": "OFF"'),
        "missing preset": good_presets.replace(', {"name": "sdk-full", "cacheVariables": {}}', ''),
    }
    errors = 0
    for name, text in bad_presets.items():
        if not check_presets(text):
            print(f"SDK-009 selftest forbid '{name}' not detected", file=sys.stderr)
            errors += 1
    good_manifest = {
        "schema_version": SCHEMA_VERSION, "preset": "sdk-lite", "options": {},
        "libraries": {"falcon_download.lib": {"object_count": 1, "objects": ["download.cpp.obj"]}},
        "link_closure": ["Falcon::download"], "trimming_check": "clean",
    }
    if check_manifest_schema(good_manifest):
        print("SDK-009 selftest allow (manifest) failed", file=sys.stderr)
        errors += 1
    if not check_manifest_schema({k: v for k, v in good_manifest.items() if k != "link_closure"}):
        print("SDK-009 selftest forbid 'missing link_closure' not detected", file=sys.stderr)
        errors += 1
    if not errors:
        print("SDK-009 checker self-test: allow 2/2, forbid %d/%d" % (len(bad_presets) + 1,
                                                                      len(bad_presets) + 1))
    return errors


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", type=Path)
    ap.add_argument("--check-presets", action="store_true")
    ap.add_argument("--build", type=Path)
    ap.add_argument("--consumer-build", type=Path)
    ap.add_argument("--preset")
    ap.add_argument("--output", type=Path)
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    if args.self_test:
        return 1 if self_test() else 0
    failures: list[str] = []
    if args.repo and args.check_presets:
        failures += check_presets((args.repo.resolve() / "CMakePresets.json")
                                  .read_text(encoding="utf-8"))
    if args.build:
        manifest, errors = build_manifest(args.build.resolve(),
                                          args.consumer_build.resolve() if args.consumer_build else None,
                                          args.preset)
        failures += errors
        if manifest:
            failures += check_manifest_schema(manifest)
            text = json.dumps(manifest, ensure_ascii=False, indent=2) + "\n"
            if args.output:
                args.output.resolve().write_text(text, encoding="utf-8")
                print("SDK-009 manifest written:", args.output.resolve())
            else:
                print(text)
    if not (args.check_presets or args.build):
        ap.error("specify --check-presets, --build or --self-test")
    for f in failures:
        print("SDK-009:", f, file=sys.stderr)
    if not failures and args.check_presets and not args.build:
        print("SDK-009 preset combinations: clean")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
