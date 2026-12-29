#!/usr/bin/env python3
"""MED-024: verify independent video/music integration mode comparison.

Checks deterministic invariants of the three delivery modes produced by
examples/media_playback_modes/media_modes_demo.cpp:
  direct: two playback passes hit the origin for every chunk
  cache:  first pass fetches and verifies chunks, second pass hits cache only
  swarm:  app-scoped peer sources + coalesced playback/download, cross-app
          lookup with the same digest is denied
"""
import argparse
import json
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

SCHEMA_VERSION = 1
REQUIRED_PROFILES = {"video", "music"}
REQUIRED_MODES = {"direct", "cache", "swarm"}


class ModeError(Exception):
    pass


def utc_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def validate_report(doc) -> list[str]:
    errors: list[str] = []
    if not isinstance(doc, dict):
        return ["bad_report_root"]
    if doc.get("schema_version") != SCHEMA_VERSION or doc.get("task") != "MED-024":
        errors.append("bad_report_header")
    profiles = doc.get("profiles")
    if not isinstance(profiles, list):
        return errors + ["bad_profiles"]
    seen = set()
    for profile in profiles:
        if not isinstance(profile, dict):
            errors.append("bad_profile_object")
            continue
        name = profile.get("profile")
        if name not in REQUIRED_PROFILES or name in seen:
            errors.append(f"bad_or_duplicate_profile:{name}")
            continue
        seen.add(name)
        total = profile.get("total_bytes")
        chunks = profile.get("chunk_count")
        if not isinstance(total, int) or total <= 0 or not isinstance(chunks, int) or chunks <= 0:
            errors.append(f"{name}:bad_size")
            continue
        modes = {}
        for entry in profile.get("modes", []):
            if isinstance(entry, dict) and isinstance(entry.get("mode"), str):
                modes[entry["mode"]] = entry
        if set(modes) != REQUIRED_MODES:
            errors.append(f"{name}:missing_modes")
            continue
        direct = modes["direct"]
        cache = modes["cache"]
        swarm = modes["swarm"]
        if (direct["upstream_bytes"] != 2 * total or
                direct["upstream_requests"] != 2 * chunks or
                direct["cache_hit_bytes"] != 0):
            errors.append(f"{name}:direct_not_origin_only")
        if (cache["upstream_bytes"] != total or
                cache["upstream_requests"] != chunks or
                cache["cache_hit_bytes"] != total or
                cache["quota_used_bytes"] != total):
            errors.append(f"{name}:cache_replay_invariant")
        if (swarm["upstream_bytes"] != total or
                swarm["upstream_requests"] != chunks or
                swarm["swarm_bytes"] != total or
                swarm["coalesced_waiters"] != chunks or
                swarm["cross_app_denials"] < 1):
            errors.append(f"{name}:swarm_isolation_or_coalescing_invariant")
    missing = REQUIRED_PROFILES - seen
    for name in sorted(missing):
        errors.append(f"missing_profile:{name}")
    return errors


def sample_report() -> dict:
    profiles = []
    for name, chunks, chunk_size in (("video", 8, 4096), ("music", 4, 2048)):
        total = chunks * chunk_size
        profiles.append({
            "profile": name,
            "total_bytes": total,
            "chunk_count": chunks,
            "modes": [
                {"mode": "direct", "upstream_requests": 2 * chunks,
                 "upstream_bytes": 2 * total, "cache_hit_bytes": 0,
                 "swarm_bytes": 0, "coalesced_waiters": 0,
                 "cross_app_denials": 0, "quota_used_bytes": 0},
                {"mode": "cache", "upstream_requests": chunks,
                 "upstream_bytes": total, "cache_hit_bytes": total,
                 "swarm_bytes": 0, "coalesced_waiters": 0,
                 "cross_app_denials": 0, "quota_used_bytes": total},
                {"mode": "swarm", "upstream_requests": chunks,
                 "upstream_bytes": total, "cache_hit_bytes": 0,
                 "swarm_bytes": total, "coalesced_waiters": chunks,
                 "cross_app_denials": 1, "quota_used_bytes": 0},
            ],
        })
    return {
        "schema_version": SCHEMA_VERSION,
        "task": "MED-024",
        "platform": "windows-x86_64",
        "commit": "local",
        "measured_at": utc_now(),
        "profiles": profiles,
    }


def self_test() -> int:
    allowed = 0
    forbidden = 0
    valid = sample_report()
    if validate_report(valid):
        raise AssertionError(f"valid report rejected: {validate_report(valid)}")
    allowed += 1

    def expect_forbid(name: str, mutate) -> None:
        nonlocal forbidden
        doc = json.loads(json.dumps(valid))
        mutate(doc)
        if not validate_report(doc):
            raise AssertionError(f"forbid case '{name}' unexpectedly passed")
        forbidden += 1

    expect_forbid("direct_cache_hit",
                  lambda d: d["profiles"][0]["modes"][0].update(cache_hit_bytes=4096))
    expect_forbid("cache_replay_upstream",
                  lambda d: d["profiles"][0]["modes"][1].update(upstream_bytes=2 * 8 * 4096))
    expect_forbid("swarm_no_coalescing",
                  lambda d: d["profiles"][0]["modes"][2].update(coalesced_waiters=0))
    expect_forbid("swarm_cross_app_leak",
                  lambda d: d["profiles"][0]["modes"][2].update(cross_app_denials=0))
    expect_forbid("missing_music_profile",
                  lambda d: d["profiles"].pop())
    expect_forbid("missing_direct_mode",
                  lambda d: d["profiles"][1]["modes"].pop(0))
    print(f"MED-024 self-test: allow {allowed}/{allowed}, forbid {forbidden}/{forbidden}")
    return 0


def write_json(path: Path, doc) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(doc, ensure_ascii=False, indent=2) + "\n",
                    encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description="MED-024 playback modes verifier")
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("self-test").set_defaults(
        func=lambda _a: self_test())
    p = sub.add_parser("run-demo")
    p.add_argument("--demo", required=True)
    p.add_argument("--output", required=True)
    p.add_argument("--platform", required=True)
    p.add_argument("--commit", required=True)
    p.set_defaults(func=run_demo)
    p = sub.add_parser("check-report")
    p.add_argument("--report", required=True)
    p.set_defaults(func=check_report)
    args = parser.parse_args()
    try:
        return args.func(args)
    except (ModeError, OSError, ValueError, subprocess.SubprocessError) as e:
        print(f"MED-024 error: {e}", file=sys.stderr)
        return 1


def run_demo(args) -> int:
    proc = subprocess.run([args.demo, "--profile", "all"], text=True,
                          capture_output=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        raise ModeError(f"demo failed ({proc.returncode}): {proc.stderr.strip()}")
    profiles = json.loads(proc.stdout)
    report = {
        "schema_version": SCHEMA_VERSION,
        "task": "MED-024",
        "platform": args.platform,
        "commit": args.commit,
        "measured_at": utc_now(),
        "profiles": profiles,
    }
    errors = validate_report(report)
    if errors:
        raise ModeError("; ".join(errors))
    write_json(Path(args.output), report)
    print(f"MED-024 demo PASS: {len(profiles)} profiles, "
          f"{len(REQUIRED_MODES)} modes each")
    return 0


def check_report(args) -> int:
    doc = json.loads(Path(args.report).read_text(encoding="utf-8"))
    errors = validate_report(doc)
    if errors:
        raise ModeError("; ".join(errors))
    print(f"MED-024 report PASS: platform={doc.get('platform')} "
          f"profiles={len(doc['profiles'])}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
