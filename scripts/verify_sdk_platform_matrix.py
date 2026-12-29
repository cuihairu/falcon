#!/usr/bin/env python3
"""SDK-024: guard the four-state platform support matrix and its evidence.

Distinguishes four explicit states per platform/architecture:
  compile_verified, sample_run_verified, device_verified, untested.

Logical invariants: sample_run_verified implies compile_verified;
device_verified implies sample_run_verified and at least one device evidence
path; every entry must list untested_items, and every cited evidence file must
exist in the repository.

Usage:
  python3 scripts/verify_sdk_platform_matrix.py --self-test
  python3 scripts/verify_sdk_platform_matrix.py --repo <root>
"""
import argparse
import json
from pathlib import Path
import sys

REQUIRED_PLATFORMS = {
    ("Windows", "x86_64"), ("Linux", "x86_64"),
    ("macOS", "x86_64"), ("macOS", "arm64"),
    ("Android", "arm64-v8a"), ("iOS", "arm64"),
    ("HarmonyOS", "arm64-v8a"),
}
STATE_LABELS = ("编译成功", "样例运行", "真机验证", "未测")
DOC_PATH = Path("docs/design/sdk-platform-matrix.zh.md")
MATRIX_PATH = Path("docs/performance/sdk-platform-matrix.json")


def check_matrix(data: dict, repo: Path | None = None) -> list[str]:
    errors: list[str] = []
    if data.get("schema_version") != 1:
        errors.append(f"unexpected schema_version: {data.get('schema_version')}")
    defs = data.get("state_definitions", {})
    for key in ("compile_verified", "sample_run_verified", "device_verified", "untested"):
        if not isinstance(defs.get(key), str) or not defs[key].strip():
            errors.append(f"missing state definition: {key}")
    entries = data.get("platforms", [])
    seen = set()
    for entry in entries:
        key = (entry.get("platform"), entry.get("architecture"))
        if key in seen:
            errors.append(f"duplicate platform entry: {key}")
        seen.add(key)
        for flag in ("compile_verified", "sample_run_verified", "device_verified"):
            if not isinstance(entry.get(flag), bool):
                errors.append(f"{key}: non-boolean {flag}")
        if entry.get("sample_run_verified") and not entry.get("compile_verified"):
            errors.append(f"{key}: sample_run_verified without compile_verified")
        if entry.get("device_verified") and not entry.get("sample_run_verified"):
            errors.append(f"{key}: device_verified without sample_run_verified")
        evidence = entry.get("evidence", [])
        untested = entry.get("untested_items", [])
        if not isinstance(evidence, list) or not all(isinstance(x, str) for x in evidence):
            errors.append(f"{key}: invalid evidence list")
            evidence = []
        if not isinstance(untested, list) or not untested:
            errors.append(f"{key}: missing untested_items")
        if entry.get("device_verified") and not any("device" in x.lower() for x in evidence):
            errors.append(f"{key}: device_verified without device evidence path")
        if repo is not None:
            for rel in evidence:
                if not (repo / rel).is_file():
                    errors.append(f"{key}: evidence file missing: {rel}")
    missing = REQUIRED_PLATFORMS - seen
    for key in sorted(missing):
        errors.append(f"missing platform/architecture entry: {key}")
    if not any(e.get("compile_verified") and e.get("sample_run_verified") for e in entries):
        errors.append("no platform with both compile and sample verification")
    return errors


def check_doc(doc_text: str) -> list[str]:
    errors = []
    for label in STATE_LABELS:
        if label not in doc_text:
            errors.append(f"matrix doc missing state label: {label}")
    for platform, _arch in REQUIRED_PLATFORMS:
        if platform not in doc_text:
            errors.append(f"matrix doc missing platform: {platform}")
    if MATRIX_PATH.name not in doc_text:
        errors.append(f"matrix doc does not link {MATRIX_PATH.name}")
    return errors


def self_test() -> int:
    sample = {
        "schema_version": 1,
        "state_definitions": {k: "definition" for k in
                              ("compile_verified", "sample_run_verified",
                               "device_verified", "untested")},
        "platforms": [
            {"platform": p, "architecture": a, "compile_verified": False,
             "sample_run_verified": False, "device_verified": False,
             "evidence": [], "untested_items": ["toolchain"]}
            for p, a in sorted(REQUIRED_PLATFORMS)
        ],
    }
    sample["platforms"][0].update({
        "compile_verified": True, "sample_run_verified": True,
        "evidence": ["docs/performance/sdk-build-benchmarks.json"]})
    errors = check_matrix(sample)
    assert not errors, errors
    assert not check_doc("\n".join([*STATE_LABELS, *sorted({p for p, _ in REQUIRED_PLATFORMS}),
                                    MATRIX_PATH.name]))

    bad = json.loads(json.dumps(sample))
    bad["platforms"][0]["device_verified"] = True
    assert check_matrix(bad), "failed to reject device_verified without device evidence"
    bad = json.loads(json.dumps(sample))
    bad["platforms"][0]["untested_items"] = []
    assert check_matrix(bad), "failed to reject missing untested_items"
    bad = json.loads(json.dumps(sample))
    bad["platforms"].pop(0)
    assert check_matrix(bad), "failed to reject missing platform entry"
    assert check_doc("only compile"), "failed to reject doc missing state labels"
    print("SDK-024 self-test: allow 2/2, forbid 4/4")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--repo")
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    if not args.repo:
        ap.error("--repo is required")
    repo = Path(args.repo).resolve()
    data = json.loads((repo / MATRIX_PATH).read_text(encoding="utf-8"))
    errors = check_matrix(data, repo) + check_doc(
        (repo / DOC_PATH).read_text(encoding="utf-8"))
    for err in errors:
        print(err)
    print(f"SDK-024 platform matrix: {'clean' if not errors else 'FAILED'}")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
