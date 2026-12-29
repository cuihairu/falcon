#!/usr/bin/env python3
"""MED-001: five media layer boundary and media-off base build guard.

Modes:
  --self-test                       checker allow/forbid self tests
  --repo <root> --build-dir <dir>   repository + build static invariants

The five layers are Stream (byte_source.hpp), Cache (cache_store.hpp),
Content (content_manifest.hpp), Playback policy (playback_policy.hpp) and
Swarm (swarm_source.hpp). Only the documented include directions are allowed,
and a media-off base build must contain zero media objects or link references.
"""
import argparse
import json
import re
import sys
from pathlib import Path

LAYER_HEADERS = {
    "stream": "libs/media/include/falcon/media/byte_source.hpp",
    "cache": "libs/media/include/falcon/media/cache_store.hpp",
    "content": "libs/media/include/falcon/media/content_manifest.hpp",
    "policy": "libs/media/include/falcon/media/playback_policy.hpp",
    "swarm": "libs/media/include/falcon/media/swarm_source.hpp",
}
STEM_TO_LAYER = {Path(rel).stem: name for name, rel in LAYER_HEADERS.items()}
ALLOWED_INCLUDES = {
    "stream": set(),
    "cache": {"content"},
    "content": set(),
    "policy": {"stream", "content"},
    "swarm": {"content"},
}
FORBIDDEN_TOKENS = (
    "falcon/http/", "falcon/daemon/", "apps/desktop", "QObject",
    "falcon_connects/", "falcon/drives/",
)
MEDIA_BUILD_TOKENS = ("libs/media/", "plugins/hls/", "plugins/dash/", "falcon_media")
BASE_PRESETS = ("sdk-lite", "mob-lite", "mob-extended")


def layer_includes(text: str) -> set[str]:
    stems = re.findall(r"#include\s+<falcon/media/([a-z_]+)\.hpp>", text)
    return {STEM_TO_LAYER[stem] for stem in stems if stem in STEM_TO_LAYER}


def check_layer_directions(headers: dict[str, str]) -> list[str]:
    errors: list[str] = []
    for name, text in headers.items():
        found = layer_includes(text)
        illegal = found - ALLOWED_INCLUDES[name] - {name}
        if illegal:
            errors.append(f"layer '{name}' illegally includes {sorted(illegal)}")
        for token in FORBIDDEN_TOKENS:
            if token in text:
                errors.append(f"layer '{name}' leaks transport/host token '{token}'")
    return errors


def check_build(build_dir: Path) -> list[str]:
    errors: list[str] = []
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        return [f"missing CMakeCache.txt in {build_dir}"]
    cache_text = cache.read_text(encoding="utf-8", errors="replace")
    media_on = bool(re.search(r"^FALCON_ENABLE_MEDIA:BOOL=ON$", cache_text, re.M))
    hls_on = bool(re.search(r"^FALCON_ENABLE_HLS:BOOL=ON$", cache_text, re.M))

    ninja = build_dir / "build.ninja"
    if ninja.is_file():
        ninja_text = ninja.read_text(encoding="utf-8", errors="replace")
        hits = [tok for tok in MEDIA_BUILD_TOKENS if tok in ninja_text]
        if (not media_on) and (not hls_on) and hits:
            errors.append(f"media-off base build contains media tokens: {hits}")
        if media_on and "libs/media/" not in ninja_text:
            errors.append("FALCON_ENABLE_MEDIA=ON but ninja has no libs/media objects")
    return errors


def check_repo(repo: Path, build_dir: Path) -> list[str]:
    errors: list[str] = []
    for name, rel in LAYER_HEADERS.items():
        if not (repo / rel).is_file():
            errors.append(f"missing layer {name}: {rel}")
    if errors:
        return errors
    headers = {name: (repo / rel).read_text(encoding="utf-8")
               for name, rel in LAYER_HEADERS.items()}
    errors.extend(check_layer_directions(headers))

    root_cmake = (repo / "CMakeLists.txt").read_text(encoding="utf-8")
    if not re.search(r"option\(FALCON_ENABLE_MEDIA\b[^\n]*OFF\)", root_cmake):
        errors.append("root CMakeLists must default FALCON_ENABLE_MEDIA to OFF")
    if not re.search(r"if\(FALCON_ENABLE_MEDIA\)\s*\n\s*add_subdirectory\(libs/media\)", root_cmake):
        errors.append("root CMakeLists must gate libs/media on FALCON_ENABLE_MEDIA")

    media_cmake = (repo / "libs/media/CMakeLists.txt").read_text(encoding="utf-8")
    for required in ("add_library(falcon_media", "Falcon::media", "LABELS MED-001",
                     "EXPORT FalconTargets"):
        if required not in media_cmake:
            errors.append(f"libs/media/CMakeLists.txt missing {required}")

    presets = repo / "CMakePresets.json"
    if presets.is_file():
        data = json.loads(presets.read_text(encoding="utf-8"))
        for preset in data.get("configurePresets", []):
            if preset.get("name") in BASE_PRESETS:
                cache_vars = preset.get("cacheVariables", {})
                for flag in ("FALCON_ENABLE_MEDIA", "FALCON_ENABLE_HLS"):
                    if cache_vars.get(flag) == "ON" or cache_vars.get(flag) is True:
                        errors.append(f"base preset '{preset['name']}' enables {flag}")

    errors.extend(check_build(build_dir))
    return errors


def self_test() -> int:
    allow_headers = {
        "stream": "#include <cstdint>\n",
        "cache": "#include <falcon/media/content_manifest.hpp>\n",
        "content": "#include <string>\n",
        "policy": "#include <falcon/media/content_manifest.hpp>\n#include <falcon/media/byte_source.hpp>\n",
        "swarm": "#include <falcon/media/content_manifest.hpp>\n",
    }
    forbid_headers = [
        {"stream": "#include <falcon/media/cache_store.hpp>\n"},
        {"cache": "#include <falcon/media/playback_policy.hpp>\n"},
        {"content": "#include <falcon/media/swarm_source.hpp>\n"},
        {"policy": "#include <falcon/media/cache_store.hpp>\n"},
        {"swarm": "#include <falcon/media/playback_policy.hpp>\n"},
        {"stream": "// #include <falcon/http/stream_reader.hpp>\n"},
        {"policy": "// includes <falcon/daemon/daemon.hpp>\n"},
    ]
    assert not check_layer_directions(allow_headers), "allow fixture must pass"
    for i, fixture in enumerate(forbid_headers):
        assert check_layer_directions(fixture), f"forbid fixture {i} must fail"
    print("MED-001 layer self-test: allow 1/1, forbid 7/7")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--repo", type=Path)
    parser.add_argument("--build-dir", type=Path)
    args = parser.parse_args()

    if args.self_test:
        return self_test()
    if not args.repo or not args.build_dir:
        parser.error("--repo and --build-dir are required unless --self-test is set")
    errors = check_repo(args.repo.resolve(), args.build_dir.resolve())
    if errors:
        print("MED-001 layer boundaries FAILED:")
        for err in errors:
            print(f"  - {err}")
        return 1
    print("MED-001 layer boundaries: clean")
    return 0


if __name__ == "__main__":
    sys.exit(main())
