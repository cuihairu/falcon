#!/usr/bin/env python3
"""MOB-010: verify mobile-oriented minimal and extended protocol configurations.

For each configuration (mob-lite: HTTP/HTTPS only; mob-extended: HTTP + FTP +
WebDAV + Metalink), configure/build the SDK, install it, build a standalone
public-header consumer against the install prefix, and assert:

  * link closure contains no Qt / Daemon / Desktop / connects / drives targets;
  * unselected protocol objects are not compiled into the SDK libraries;
  * DownloadEngine::get_supported_protocols() and is_url_supported() match the
    build options;
  * disabled protocol URLs are rejected with UnsupportedProtocolException;
  * artifact sizes of installed libraries and the consumer are recorded.

Usage:
  python3 scripts/verify_mobile_protocol_configs.py --self-test
  python3 scripts/verify_mobile_protocol_configs.py --check-presets <CMakePresets.json>
  python3 scripts/verify_mobile_protocol_configs.py --check-report <report.json>
  python3 scripts/verify_mobile_protocol_configs.py --repo <root> \
      --prefix <cmake-prefix> --work-dir <dir> --output <report.json>
"""
import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from generate_sdk_build_manifest import parse_cache_options
from verify_sdk_build_trimming import (
    DISABLED_OBJECT_PATTERNS,
    REQUIRED_OBJECTS,
    SDK_LIBS,
    parse_sdk_objects,
)

SCHEMA_VERSION = 1
CONFIGS = ("mob-lite", "mob-extended")
LITE_OFF_OPTIONS = (
    "FALCON_BUILD_DAEMON", "FALCON_BUILD_DESKTOP", "FALCON_BUILD_CLI",
    "FALCON_BUILD_SWARMD", "FALCON_ENABLE_FTP", "FALCON_ENABLE_BITTORRENT",
    "FALCON_ENABLE_SFTP", "FALCON_ENABLE_WEBDAV", "FALCON_ENABLE_METALINK",
    "FALCON_ENABLE_THUNDER", "FALCON_ENABLE_QQDL", "FALCON_ENABLE_FLASHGET",
    "FALCON_ENABLE_ED2K", "FALCON_ENABLE_HLS", "FALCON_ENABLE_RESOURCE_BROWSER",
    "FALCON_ENABLE_CLOUD_STORAGE", "FALCON_ENABLE_RESOURCE_SEARCH",
    "FALCON_ENABLE_CONFIG_MANAGER",
)
FORBIDDEN_LINK_TOKENS = (
    "Qt6", "falcon_daemon", "falcon-desktop", "falcon_connects",
    "falcon_task_files", "falcon_drives", "libssh2", "libtorrent", "libsmb2",
)
PROTOCOL_OPTIONS = (
    ("FALCON_ENABLE_HTTP", "http"),
    ("FALCON_ENABLE_FTP", "ftp"),
    ("FALCON_ENABLE_WEBDAV", "webdav"),
    ("FALCON_ENABLE_METALINK", "metalink"),
)
PROBE_URLS = (
    "http://127.0.0.1:1/fixture.bin",
    "https://127.0.0.1:1/fixture.bin",
    "ftp://127.0.0.1:1/fixture.bin",
    "dav://127.0.0.1:1/fixture.bin",
    "metalink://127.0.0.1:1/fixture.meta4",
    "magnet:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567",
    "ed2k://|file|fixture.bin|1|0123456789abcdef0123456789abcdef|/",
    "sftp://127.0.0.1:1/fixture.bin",
)


def check_presets(text: str) -> list[str]:
    errors: list[str] = []
    try:
        data = json.loads(text)
    except json.JSONDecodeError as e:
        return [f"invalid CMakePresets.json: {e}"]
    by_name = {p.get("name"): p for p in data.get("configurePresets", [])}
    for name in CONFIGS:
        if name not in by_name:
            errors.append(f"missing mobile configure preset: {name}")
    def resolve_vars(name: str) -> dict:
        preset = by_name.get(name, {})
        parent = preset.get("inherits")
        variables = resolve_vars(parent) if parent else {}
        variables.update(preset.get("cacheVariables", {}))
        return variables

    lite = by_name.get("mob-lite", {})
    if lite.get("inherits") != "sdk-lite":
        errors.append("mob-lite should inherit sdk-lite")
    lite_vars = resolve_vars("mob-lite")
    if lite_vars.get("FALCON_ENABLE_HTTP") != "ON":
        errors.append("mob-lite must enable FALCON_ENABLE_HTTP")
    for opt in LITE_OFF_OPTIONS:
        if lite_vars.get(opt) != "OFF":
            errors.append(f"mob-lite must disable {opt}")
    extended = by_name.get("mob-extended", {})
    if extended.get("inherits") != "mob-lite":
        errors.append("mob-extended should inherit mob-lite")
    ext_vars = resolve_vars("mob-extended")
    for opt in ("FALCON_ENABLE_FTP", "FALCON_ENABLE_WEBDAV", "FALCON_ENABLE_METALINK"):
        if ext_vars.get(opt) != "ON":
            errors.append(f"mob-extended must enable {opt}")
    return errors


def check_closure(closure: list[str]) -> list[str]:
    return [f"forbidden link target: {line}" for line in closure
            if any(token in line for token in FORBIDDEN_LINK_TOKENS)]


PROTOCOL_OBJECT_PATTERNS = {
    "ftp": "plugins/ftp/",
    "webdav": "plugins/webdav/",
    "metalink": "plugins/metalink/",
}


def expected_protocols(options: dict[str, str]) -> list[str]:
    return sorted(protocol for opt, protocol in PROTOCOL_OPTIONS
                  if options.get(opt) == "ON")


def check_config_trimming(ninja_text: str, expected: list[str]) -> list[str]:
    """SDK-003 trimming rules, relaxed only for protocols enabled by this config."""
    errors: list[str] = []
    objects = parse_sdk_objects(ninja_text)
    present = [lib for lib in SDK_LIBS if lib in objects]
    if len(present) < 3:
        return [f"expected >=3 SDK static libraries in build.ninja, got {present}"]
    all_objects = [obj for lib in present for obj in objects[lib]]
    allowed = {PROTOCOL_OBJECT_PATTERNS[p] for p in expected
               if p in PROTOCOL_OBJECT_PATTERNS}
    for pattern in DISABLED_OBJECT_PATTERNS:
        if pattern in allowed:
            continue
        hits = [obj for obj in all_objects
                if f"/{pattern}" in obj or obj.startswith(pattern)]
        if hits:
            errors.append(f"unselected module objects compiled into SDK ({pattern}): {hits[:3]}")
    flattened = "/".join(all_objects)
    for need in REQUIRED_OBJECTS:
        if need not in flattened:
            errors.append(f"required minimal HTTP object missing: {need}")
    return errors


def check_report(report: dict) -> list[str]:
    errors: list[str] = []
    if report.get("schema_version") != SCHEMA_VERSION:
        errors.append(f"unexpected schema_version: {report.get('schema_version')}")
    configs = report.get("configs", {})
    for name in CONFIGS:
        entry = configs.get(name)
        if not isinstance(entry, dict):
            errors.append(f"missing config entry: {name}")
            continue
        expected = sorted(entry.get("expected_protocols", []))
        declared = sorted(entry.get("protocols", []))
        if expected != declared:
            errors.append(f"{name}: declared protocols {declared} != expected {expected}")
        if name == "mob-lite" and expected != ["http"]:
            errors.append(f"mob-lite must declare only [http], got {expected}")
        if name == "mob-extended" and expected != ["ftp", "http", "metalink", "webdav"]:
            errors.append(f"mob-extended must declare FTP/WebDAV/Metalink + HTTP, got {expected}")
        errors.extend(f"{name}: {err}" for err in check_closure(entry.get("link_closure", [])))
        if entry.get("trimming_check") != "clean":
            errors.append(f"{name}: trimming check is not clean")
        checks = entry.get("url_checks", [])
        if len(checks) != len(PROBE_URLS):
            errors.append(f"{name}: expected {len(PROBE_URLS)} URL probes, got {len(checks)}")
        for check in checks:
            url = check.get("url", "")
            protocol = check.get("protocol", "")
            expected_supported = protocol in expected
            if check.get("supported") != expected_supported:
                errors.append(f"{name}: is_url_supported mismatch for {url}")
            if not expected_supported:
                if "No handler for URL" not in check.get("error", ""):
                    errors.append(f"{name}: missing disabled-protocol error for {url}")
            elif check.get("error"):
                errors.append(f"{name}: unexpected error for supported {url}")
        sizes = entry.get("artifact_sizes", {})
        if not sizes or any(not isinstance(v, int) or v <= 0 for v in sizes.values()):
            errors.append(f"{name}: missing or non-positive artifact sizes")
    lite = configs.get("mob-lite", {}).get("artifact_sizes", {})
    ext = configs.get("mob-extended", {}).get("artifact_sizes", {})
    if lite and ext:
        shared = set(lite) & set(ext)
        if not shared:
            errors.append("no shared artifact to compare between lite and extended")
        elif ext.get("falcon_protocols.lib", 0) <= lite.get("falcon_protocols.lib", 0):
            errors.append("extended falcon_protocols.lib is not larger than lite")
    return errors


def run(cmd: list[str], extra_path: list[Path] | None = None) -> None:
    print(f"+ {' '.join(str(c) for c in cmd)}", flush=True)
    env = os.environ.copy()
    if extra_path:
        env["PATH"] = os.pathsep.join(str(p) for p in extra_path
                                      if p.is_dir()) + os.pathsep + env.get("PATH", "")
    subprocess.run([str(c) for c in cmd], check=True, env=env)


def build_config(repo: Path, prefix: Path, work: Path, config: str) -> dict:
    build = work / config / "build"
    install = work / config / "install"
    consumer_build = work / config / "consumer-build"
    run(["cmake", "-S", repo, "-B", build, "-G", "Ninja", "--preset", config,
         f"-DCMAKE_INSTALL_PREFIX={install}", f"-DCMAKE_PREFIX_PATH={prefix}"])
    # Build all default targets so full-project install rules (e.g. connects)
    # find their artifacts; the consumer still links ONLY Falcon::download.
    run(["cmake", "--build", build])
    run(["cmake", "--install", build])

    options = parse_cache_options((build / "CMakeCache.txt").read_text(
        encoding="utf-8", errors="replace"))
    expected = expected_protocols(options)
    ninja_text = (build / "build.ninja").read_text(encoding="utf-8", errors="replace")
    trimming_errors = check_config_trimming(ninja_text, expected)
    objects = parse_sdk_objects(ninja_text)
    if trimming_errors:
        raise RuntimeError(f"{config}: trimming failed: {trimming_errors}")

    consumer_src = repo / "examples" / "sdk_mobile_capabilities"
    run(["cmake", "-S", consumer_src, "-B", consumer_build, "-G", "Ninja",
         f"-DCMAKE_PREFIX_PATH={install};{prefix}", "-DCMAKE_BUILD_TYPE=Release"])
    run(["cmake", "--build", consumer_build])
    closure = [line.strip() for line in
               (consumer_build / "sdk_link_closure.txt").read_text(encoding="utf-8").splitlines()
               if line.strip()]
    closure_errors = check_closure(closure)
    if closure_errors:
        raise RuntimeError(f"{config}: closure failed: {closure_errors}")
    report_path = work / config / "capabilities.json"
    exe = consumer_build / ("sdk_mobile_capabilities.exe" if sys.platform == "win32"
                            else "sdk_mobile_capabilities")
    run([exe, ",".join(expected), ",".join(PROBE_URLS), report_path],
        extra_path=[prefix / "bin", install / "bin"])
    capabilities = json.loads(report_path.read_text(encoding="utf-8"))
    if capabilities["protocols"] != expected:
        raise RuntimeError(f"{config}: runtime protocols differ from build options")

    sizes = {}
    lib_dir = install / "lib"
    sdk_artifacts = set(SDK_LIBS) | {
        "falcon_plugin_ftp.lib", "falcon_plugin_webdav.lib", "libmetalink.lib"
    }
    for lib_name in sorted(sdk_artifacts & set(objects)):
        candidate = lib_dir / lib_name
        if candidate.is_file():
            sizes[lib_name] = candidate.stat().st_size
    sizes[exe.name] = exe.stat().st_size
    return {
        "preset": config,
        "options": {k: v for k, v in options.items()
                    if k in ("CMAKE_BUILD_TYPE", "FALCON_ENABLE_HTTP", "FALCON_ENABLE_FTP",
                             "FALCON_ENABLE_WEBDAV", "FALCON_ENABLE_METALINK",
                             "FALCON_BUILD_DAEMON", "FALCON_BUILD_DESKTOP",
                             "FALCON_BUILD_CLI", "FALCON_BUILD_SWARMD")},
        "expected_protocols": expected,
        "protocols": capabilities["protocols"],
        "url_checks": capabilities["url_checks"],
        "link_closure": closure,
        "object_counts": {lib: len(objects[lib]) for lib in SDK_LIBS if lib in objects},
        "artifact_sizes": sizes,
        "trimming_check": "clean",
    }


def self_test() -> int:
    presets = json.dumps({"configurePresets": [
        {"name": "sdk-lite"},
        {"name": "mob-lite", "inherits": "sdk-lite", "cacheVariables": {
            "FALCON_ENABLE_HTTP": "ON", **{opt: "OFF" for opt in LITE_OFF_OPTIONS}}},
        {"name": "mob-extended", "inherits": "mob-lite", "cacheVariables": {
            "FALCON_ENABLE_FTP": "ON", "FALCON_ENABLE_WEBDAV": "ON",
            "FALCON_ENABLE_METALINK": "ON"}},
    ]})
    assert not check_presets(presets), check_presets(presets)
    bad = json.loads(presets)
    bad["configurePresets"][1]["cacheVariables"]["FALCON_ENABLE_FTP"] = "ON"
    assert check_presets(json.dumps(bad)), "self-test failed to reject FTP in mob-lite"
    assert not check_closure(["Falcon::download", "Falcon::core", "CURL::libcurl"])
    assert check_closure(["Falcon::download", "Qt6::Core"]), "failed to reject Qt6"
    def sample_checks(expected: list[str]) -> list[dict]:
        checks = []
        for url in PROBE_URLS:
            scheme = url.split("://", 1)[0]
            protocol = {"https": "http", "ftps": "ftp", "davs": "webdav",
                        "meta4": "metalink"}.get(scheme, scheme)
            supported = protocol in expected
            checks.append({
                "url": url, "protocol": protocol, "supported": supported,
                "error": "" if supported else "Unsupported protocol: No handler for URL",
            })
        return checks

    sample = {
        "schema_version": SCHEMA_VERSION,
        "configs": {
            "mob-lite": {
                "expected_protocols": ["http"], "protocols": ["http"],
                "link_closure": ["Falcon::download"], "trimming_check": "clean",
                "url_checks": sample_checks(["http"]),
                "artifact_sizes": {"falcon_protocols.lib": 100},
            },
            "mob-extended": {
                "expected_protocols": ["ftp", "http", "metalink", "webdav"],
                "protocols": ["ftp", "http", "metalink", "webdav"],
                "link_closure": ["Falcon::download"], "trimming_check": "clean",
                "url_checks": sample_checks(["ftp", "http", "metalink", "webdav"]),
                "artifact_sizes": {"falcon_protocols.lib": 200},
            },
        },
    }
    assert not check_report(sample), check_report(sample)
    bad_report = json.loads(json.dumps(sample))
    bad_report["configs"]["mob-lite"]["url_checks"][2]["error"] = ""
    assert check_report(bad_report), "failed to reject missing disabled-protocol error"
    bad_report = json.loads(json.dumps(sample))
    bad_report["configs"]["mob-extended"]["link_closure"].append("falcon_daemon_core")
    assert check_report(bad_report), "failed to reject daemon link"
    print("MOB-010 self-test: allow 3/3, forbid 3/3")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--check-presets")
    parser.add_argument("--check-report")
    parser.add_argument("--repo")
    parser.add_argument("--prefix")
    parser.add_argument("--work-dir")
    parser.add_argument("--output")
    args = parser.parse_args()

    if args.self_test:
        return self_test()
    if args.check_presets:
        errors = check_presets(Path(args.check_presets).read_text(encoding="utf-8"))
        for err in errors:
            print(err)
        print(f"MOB-010 presets: {'clean' if not errors else 'FAILED'}")
        return 1 if errors else 0
    if args.check_report:
        errors = check_report(json.loads(Path(args.check_report).read_text(encoding="utf-8")))
        for err in errors:
            print(err)
        print(f"MOB-010 report: {'clean' if not errors else 'FAILED'}")
        return 1 if errors else 0
    if not all((args.repo, args.prefix, args.work_dir, args.output)):
        parser.error("--repo, --prefix, --work-dir and --output are required")
    repo = Path(args.repo).resolve()
    prefix = Path(args.prefix).resolve()
    work = Path(args.work_dir).resolve()
    work.mkdir(parents=True, exist_ok=True)
    report = {
        "schema_version": SCHEMA_VERSION,
        "configs": {name: build_config(repo, prefix, work, name) for name in CONFIGS},
    }
    errors = check_report(report)
    if errors:
        for err in errors:
            print(err)
        return 1
    out = Path(args.output).resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"MOB-010 report written: {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
