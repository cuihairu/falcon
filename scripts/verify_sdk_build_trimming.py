#!/usr/bin/env python3
"""SDK-003: verify compile-time trimming of the minimal HTTP SDK build.

Parses Ninja build rules for falcon_download / falcon_protocols / falcon_core
and the standalone consumer's link command to prove that unselected protocol,
media, device and daemon dependencies are neither compiled into the SDK
libraries nor linked into the consumer.

Usage:
  python3 scripts/verify_sdk_build_trimming.py --self-test
  python3 scripts/verify_sdk_build_trimming.py --repo <root>
  python3 scripts/verify_sdk_build_trimming.py --build <sdk-build> --consumer-build <consumer-build>
"""
import argparse
import re
import sys
from pathlib import Path

SDK_LIBS = ("falcon_download.lib", "falcon_protocols.lib", "falcon_core.lib",
            "falcon_scheduler.lib")
DISABLED_OBJECT_PATTERNS = (
    "plugins/ftp/", "plugins/bittorrent/", "plugins/sftp/", "plugins/webdav/",
    "plugins/metalink/", "plugins/thunder/", "plugins/qqdl/", "plugins/flashget/",
    "plugins/hls/", "plugins/dash/", "plugins/ed2k/",
    "media/", "cache/", "connects/", "daemon/", "desktop/",
)
FORBIDDEN_LINK_TOKENS = (
    "Qt6", "falcon_daemon", "falcon-desktop", "falcon_connects",
    "libssh2", "libtorrent", "libsmb2", "expat", "sqlite3", "SQLite3",
)
REQUIRED_OBJECTS = ("download.cpp.obj", "http_handler.cpp.obj", "download_engine.cpp.obj")
REQUIRED_CMAKE_OPTIONS = (
    "FALCON_ENABLE_HTTP", "FALCON_ENABLE_FTP", "FALCON_ENABLE_BITTORRENT",
    "FALCON_ENABLE_SFTP", "FALCON_ENABLE_WEBDAV", "FALCON_ENABLE_METALINK",
    "FALCON_ENABLE_HLS", "FALCON_BUILD_DAEMON", "FALCON_BUILD_DESKTOP",
)


def normalize(path: str) -> str:
    return path.replace("\\", "/")


def parse_sdk_objects(ninja_text: str) -> dict[str, list[str]]:
    result: dict[str, list[str]] = {}
    for line in ninja_text.splitlines():
        m = re.match(r"^build\s+(\S+\.lib):\s+\S+_STATIC_LIBRARY_LINKER_\S+\s+(.*)$", line)
        if not m:
            continue
        lib, deps = m.group(1), m.group(2).split(" || ", 1)[0]
        objects = [normalize(tok) for tok in deps.split() if tok.endswith(".obj")]
        result[Path(normalize(lib)).name] = objects
    return result


def check_ninja(ninja_text: str) -> list[str]:
    errors: list[str] = []
    objects = parse_sdk_objects(ninja_text)
    present_libs = [lib for lib in SDK_LIBS if lib in objects]
    if len(present_libs) < 3:
        errors.append(f"expected >=3 SDK static libraries in build.ninja, got {present_libs}")
    all_objects = [obj for lib in present_libs for obj in objects[lib]]
    for pattern in DISABLED_OBJECT_PATTERNS:
        hits = [obj for obj in all_objects if f"/{pattern}" in obj or obj.startswith(pattern)]
        if hits:
            errors.append(f"unselected module objects compiled into SDK ({pattern}): {hits[:3]}")
    flattened = "/".join(all_objects)
    for need in REQUIRED_OBJECTS:
        if need not in flattened:
            errors.append(f"required minimal HTTP object missing: {need}")
    return errors


def check_link_command(link_text: str) -> list[str]:
    errors: list[str] = []
    norm = normalize(link_text)
    for bad in FORBIDDEN_LINK_TOKENS:
        if bad.lower() in norm.lower():
            errors.append(f"forbidden dependency in consumer link command: {bad}")
    for need in ("falcon_download.lib", "falcon_protocols.lib", "falcon_core.lib"):
        if need not in norm:
            errors.append(f"expected SDK library missing from consumer link: {need}")
    return errors


def check_cmake_options(root_cmake: str, builtin_handlers: str) -> list[str]:
    errors: list[str] = []
    for opt in REQUIRED_CMAKE_OPTIONS:
        if f"option({opt}" not in root_cmake:
            errors.append(f"missing build trimming option: {opt}")
    if "FALCON_ENABLE_HTTP" not in builtin_handlers:
        errors.append("HTTP handler registration must be guarded by FALCON_ENABLE_HTTP")
    return errors


def check_real_build(sdk_build: Path, consumer_build: Path) -> list[str]:
    ninja = sdk_build / "build.ninja"
    if not ninja.is_file():
        return [f"missing {ninja}"]
    errors = check_ninja(ninja.read_text(encoding="utf-8", errors="replace"))
    commands = consumer_build / "build.ninja"
    if not commands.is_file():
        return errors + [f"missing {commands}"]
    text = commands.read_text(encoding="utf-8", errors="replace")
    link_lines = [line for line in text.splitlines()
                  if "LINK_LIBRARIES = " in line or "sdk_minimal_http.exe:" in line]
    if not link_lines:
        return errors + ["consumer link libraries not found in build.ninja"]
    errors += check_link_command("\n".join(link_lines))
    objects = parse_sdk_objects(ninja.read_text(encoding="utf-8", errors="replace"))
    print("SDK-003 compiled SDK objects:")
    for lib in SDK_LIBS:
        if lib in objects:
            print(f"  {lib}: {len(objects[lib])} objects")
    if not errors:
        print("SDK-003 minimal HTTP trimming: clean")
    return errors


SELF_TEST_GOOD_NINJA = r"""
build lib\falcon_download.lib: CXX_STATIC_LIBRARY_LINKER__falcon_download_Release libs\download\CMakeFiles\falcon_download.dir\src\download.cpp.obj
build lib\falcon_protocols.lib: CXX_STATIC_LIBRARY_LINKER__falcon_protocols_Release libs\protocols\plugins\http\CMakeFiles\falcon_plugin_http.dir\http_handler.cpp.obj libs\protocols\CMakeFiles\falcon_protocols.dir\src\builtin_protocol_handlers.cpp.obj
build lib\falcon_core.lib: CXX_STATIC_LIBRARY_LINKER__falcon_core_Release libs\core\CMakeFiles\falcon_core.dir\src\download_engine.cpp.obj
"""
SELF_TEST_POSIX_NINJA = r"""
build lib/falcon_download.lib: CXX_STATIC_LIBRARY_LINKER__falcon_download_Release libs/download/CMakeFiles/falcon_download.dir/src/download.cpp.obj
build lib/falcon_protocols.lib: CXX_STATIC_LIBRARY_LINKER__falcon_protocols_Release libs/protocols/plugins/http/CMakeFiles/falcon_plugin_http.dir/http_handler.cpp.obj libs/protocols/CMakeFiles/falcon_protocols.dir/src/builtin_protocol_handlers.cpp.obj
build lib/falcon_core.lib: CXX_STATIC_LIBRARY_LINKER__falcon_core_Release libs/core/CMakeFiles/falcon_core.dir/src/download_engine.cpp.obj
"""
SELF_TEST_GOOD_LINK = ("LINK_LIBRARIES = falcon_download.lib falcon_protocols.lib "
                       "falcon_core.lib falcon_scheduler.lib libcurl.lib libssl.lib")


def self_test() -> int:
    allow_fixtures = (
        ("windows ninja", check_ninja(SELF_TEST_GOOD_NINJA)),
        ("posix ninja", check_ninja(SELF_TEST_POSIX_NINJA)),
        ("link", check_link_command(SELF_TEST_GOOD_LINK)),
    )
    allow_errors = [f"{name}: {errs}" for name, errs in allow_fixtures if errs]
    if allow_errors:
        print("SDK-003 selftest allow failed", file=sys.stderr)
        for err in allow_errors:
            print(f"  {err}", file=sys.stderr)
        return 1
    bad_ninja = {
        "ftp object": SELF_TEST_GOOD_NINJA.replace(
            "http_handler.cpp.obj", "plugins/ftp/ftp_handler.cpp.obj"),
        "bittorrent object": SELF_TEST_GOOD_NINJA.replace(
            "builtin_protocol_handlers.cpp.obj",
            "builtin_protocol_handlers.cpp.obj libs/protocols/plugins/bittorrent/bt_handler.cpp.obj"),
        "media object": SELF_TEST_GOOD_NINJA.replace(
            "download_engine.cpp.obj",
            "download_engine.cpp.obj media/player.cpp.obj"),
        "missing http": SELF_TEST_GOOD_NINJA.replace("http_handler.cpp.obj", "util.cpp.obj"),
    }
    bad_link = {
        "Qt": SELF_TEST_GOOD_LINK + " Qt6Core.lib",
        "daemon": SELF_TEST_GOOD_LINK + " falcon_daemon_core.lib",
        "ssh2": SELF_TEST_GOOD_LINK + " libssh2.lib",
    }
    errors = 0
    for name, text in bad_ninja.items():
        if not check_ninja(text):
            print(f"SDK-003 selftest forbid '{name}' not detected", file=sys.stderr)
            errors += 1
    for name, text in bad_link.items():
        if not check_link_command(text):
            print(f"SDK-003 selftest forbid '{name}' not detected", file=sys.stderr)
            errors += 1
    if not errors:
        print("SDK-003 checker self-test: allow %d/%d, forbid %d/%d" %
              (len(allow_fixtures), len(allow_fixtures),
               len(bad_ninja) + len(bad_link), len(bad_ninja) + len(bad_link)))
    return errors


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", type=Path)
    ap.add_argument("--build", type=Path)
    ap.add_argument("--consumer-build", type=Path)
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    if args.self_test:
        return 1 if self_test() else 0
    failures: list[str] = []
    if args.repo:
        repo = args.repo.resolve()
        failures += check_cmake_options(
            (repo / "CMakeLists.txt").read_text(encoding="utf-8"),
            (repo / "libs/protocols/src/builtin_protocol_handlers.cpp").read_text(encoding="utf-8"))
    if args.build:
        if not args.consumer_build:
            ap.error("--build requires --consumer-build")
        failures += check_real_build(args.build.resolve(), args.consumer_build.resolve())
    if not args.repo and not args.build:
        ap.error("specify --repo, --build or --self-test")
    for f in failures:
        print("SDK-003:", f, file=sys.stderr)
    if not failures and args.repo and not args.build:
        print("SDK-003 build trimming options: clean")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
