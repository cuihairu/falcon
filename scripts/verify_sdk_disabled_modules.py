#!/usr/bin/env python3
"""SDK-006: verify disabled modules cause zero connections, listens,
background threads and cache writes.

Combines compile-time proof (unselected modules are not compiled into the SDK
libraries or linked into the consumer) with a runtime probe report emitted by
DisabledModuleIsolationTest (FALCON_SDK006_REPORT=<path>).

Usage:
  python3 scripts/verify_sdk_disabled_modules.py --self-test
  python3 scripts/verify_sdk_disabled_modules.py --repo <root>
  python3 scripts/verify_sdk_disabled_modules.py --build <sdk-build> \
      --consumer-build <consumer-build> --report <probe.json>
"""
import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import verify_sdk_build_trimming as trimming  # noqa: E402

ZERO_KEYS = ("connection_attempts", "listen_attempts", "cache_writes",
             "output_factory_calls")
REQUIRED_KEYS = ZERO_KEYS + ("background_threads", "denied_tasks")
MIN_DENIED_TASKS = 6


def check_report(report: dict) -> list[str]:
    errors: list[str] = []
    for key in REQUIRED_KEYS:
        if key not in report or not isinstance(report[key], int) or isinstance(report[key], bool):
            errors.append(f"runtime probe missing/invalid integer counter: {key}")
    if errors:
        return errors
    for key in ZERO_KEYS:
        if report[key] != 0:
            errors.append(f"disabled module produced non-zero {key}: {report[key]}")
    if report["background_threads"] > 0:
        errors.append(
            f"capability setup spawned background threads: {report['background_threads']}")
    if report["denied_tasks"] < MIN_DENIED_TASKS:
        errors.append(
            f"runtime probe denied too few disabled tasks: {report['denied_tasks']}")
    return errors


def check_real_build(sdk_build: Path, consumer_build: Path) -> list[str]:
    errors: list[str] = []
    ninja = sdk_build / "build.ninja"
    consumer = consumer_build / "build.ninja"
    if not ninja.is_file():
        return [f"missing {ninja}"]
    errors += trimming.check_ninja(ninja.read_text(encoding="utf-8", errors="replace"))
    if not consumer.is_file():
        return errors + [f"missing {consumer}"]
    text = consumer.read_text(encoding="utf-8", errors="replace")
    link_lines = [line for line in text.splitlines()
                  if "LINK_LIBRARIES = " in line or "sdk_minimal_http.exe:" in line]
    if not link_lines:
        return errors + ["consumer link libraries not found in build.ninja"]
    errors += trimming.check_link_command("\n".join(link_lines))
    return errors


def self_test() -> int:
    good = {k: 0 for k in ZERO_KEYS}
    good.update({"background_threads": 0, "denied_tasks": MIN_DENIED_TASKS})
    if check_report(good):
        print("SDK-006 selftest allow failed", file=sys.stderr)
        return 1
    forbidden = {
        "connection attempt": {**good, "connection_attempts": 1},
        "listen socket": {**good, "listen_attempts": 1},
        "cache write": {**good, "cache_writes": 2},
        "output factory called": {**good, "output_factory_calls": 1},
        "background thread": {**good, "background_threads": 1},
        "too few denials": {**good, "denied_tasks": 1},
        "missing counter": {k: v for k, v in good.items() if k != "cache_writes"},
    }
    errors = 0
    for name, report in forbidden.items():
        if not check_report(report):
            print(f"SDK-006 selftest forbid '{name}' not detected", file=sys.stderr)
            errors += 1
    if not errors:
        print("SDK-006 checker self-test: allow 1/1, forbid %d/%d" %
              (len(forbidden), len(forbidden)))
    return errors


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--repo", type=Path)
    ap.add_argument("--build", type=Path)
    ap.add_argument("--consumer-build", type=Path)
    ap.add_argument("--report", type=Path)
    args = ap.parse_args()
    if args.self_test:
        return 1 if self_test() else 0
    failures: list[str] = []
    if args.repo:
        root = args.repo.resolve()
        failures += trimming.check_cmake_options(
            (root / "CMakeLists.txt").read_text(encoding="utf-8", errors="replace"),
            (root / "libs/protocols/src/builtin_protocol_handlers.cpp").read_text(
                encoding="utf-8", errors="replace"))
    if args.build and args.consumer_build:
        failures += check_real_build(args.build.resolve(), args.consumer_build.resolve())
    if args.report:
        failures += check_report(json.loads(args.report.resolve().read_text(encoding="utf-8")))
    if not (args.repo or (args.build and args.consumer_build) or args.report):
        ap.error("specify an action or --self-test")
    if not failures:
        print("SDK-006 disabled module isolation: clean")
    for f in failures:
        print("SDK-006:", f, file=sys.stderr)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
