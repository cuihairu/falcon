#!/usr/bin/env python3
"""Report latest Codecov commit statuses against the 98% / 80% coverage floors.

Core libraries and SDK (libs/common, libs/connects, libs/core, libs/download,
libs/scheduler; flag core-sdk) must be >= 98%; every other first-party module
(plugins, task_files, apps/**; flag other) must be >= 80%. Reads the GitHub
commit status API used by Codecov, so it works without a Codecov API token.

Usage:
  python3 scripts/check_codecov_status.py --commit <sha>
  python3 scripts/check_codecov_status.py --statuses-json <file>
  python3 scripts/check_codecov_status.py --self-test
"""
import argparse
import json
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

CORE_COMPONENTS = {
    "core-sdk", "common", "connects", "core", "download", "scheduler",
}
CORE_FLOOR = 98.0
OTHER_FLOOR = 80.0
PERCENT = re.compile(r"(\d+(?:\.\d+)?)%")


def parse_statuses(statuses: list[dict]) -> list[dict]:
    """Extract Codecov project component coverages from commit statuses."""
    rows = []
    for item in statuses:
        context = item.get("context", "")
        if not context.startswith("codecov/project"):
            continue
        name = context[len("codecov/project"):].lstrip("/") or "default"
        description = item.get("description", "")
        found = PERCENT.search(description)
        percent = float(found.group(1)) if found else None
        floor = CORE_FLOOR if name in CORE_COMPONENTS else OTHER_FLOOR
        rows.append({
            "component": name,
            "percent": percent,
            "floor": floor,
            "description": description,
            "state": item.get("state", ""),
            "ok": percent is not None and percent >= floor,
        })
    return sorted(rows, key=lambda r: r["component"])


def evaluate(rows: list[dict]) -> tuple[str, list[str]]:
    """Return a human-readable report and the list of failing components."""
    lines = ["Codecov coverage vs policy (core/SDK >= 98%, other >= 80%):"]
    failures = []
    for row in rows:
        pct = "n/a" if row["percent"] is None else f"{row['percent']:.2f}%"
        mark = "PASS" if row["ok"] else "FAIL"
        lines.append(f"  {mark}  {row['component']:<12} {pct:>7}  floor {row['floor']:.0f}%")
        if not row["ok"]:
            failures.append(row["component"])
    if failures:
        lines.append("Failing: " + ", ".join(failures))
    else:
        lines.append("All reported Codecov components meet their floors.")
    return "\n".join(lines), failures


def xml_coverage(path: str, prefix: str = "") -> tuple[int, int, dict[str, tuple[int, int]]]:
    """Return (covered, total, per-component counts) from a Cobertura XML."""
    covered = total = 0
    by_comp: dict[str, tuple[int, int]] = {}
    for cls in ET.parse(path).getroot().iter("class"):
        filename = cls.get("filename", "")
        if prefix and not filename.startswith(prefix):
            continue
        lines = cls.find("lines")
        if lines is None:
            continue
        hit = sum(1 for line in lines if line.get("hits") != "0")
        count = len(lines)
        covered += hit
        total += count
        parts = filename.split("/")
        comp = parts[1] if len(parts) > 1 and parts[0] == "libs" else "apps"
        c, t = by_comp.get(comp, (0, 0))
        by_comp[comp] = (c + hit, t + count)
    return covered, total, by_comp


def evaluate_xml(core_xml: str, other_xml: str) -> tuple[str, list[str]]:
    """Evaluate gcovr XML reports against the 98% / 80% coverage floors."""
    core_cov, core_tot, by_comp = xml_coverage(core_xml)
    other_cov, other_tot, _ = xml_coverage(other_xml)
    lines = ["gcovr compiled-line coverage vs policy (core/SDK >= 98%, other >= 80%):"]
    failures: list[str] = []
    core_pct = 100.0 * core_cov / core_tot if core_tot else 0.0
    lines.append(f"  {'PASS' if core_pct >= CORE_FLOOR else 'FAIL'}  core-sdk      {core_pct:7.2f}%  floor 98%  ({core_cov}/{core_tot})")
    if core_pct < CORE_FLOOR:
        failures.append("core-sdk")
    for comp in sorted(by_comp):
        c, t = by_comp[comp]
        pct = 100.0 * c / t if t else 0.0
        lines.append(f"  {'PASS' if pct >= CORE_FLOOR else 'FAIL'}  {comp:<12}  {pct:7.2f}%  floor 98%  ({c}/{t})")
        if pct < CORE_FLOOR:
            failures.append(comp)
    other_pct = 100.0 * other_cov / other_tot if other_tot else 0.0
    lines.append(f"  {'PASS' if other_pct >= OTHER_FLOOR else 'FAIL'}  other         {other_pct:7.2f}%  floor 80%  ({other_cov}/{other_tot})")
    if other_pct < OTHER_FLOOR:
        failures.append("other")
    if failures:
        lines.append("Failing: " + ", ".join(failures))
    else:
        lines.append("All gcovr coverage floors met.")
    return "\n".join(lines), failures


def origin_slug() -> str:
    """Derive owner/repo from the local git origin URL (no GraphQL call)."""
    url = subprocess.check_output(
        ["git", "remote", "get-url", "origin"], text=True
    ).strip()
    match = re.search(r"(?:github\.com[:/])([^/]+/[^/]+?)(?:\.git)?$", url)
    if not match:
        raise ValueError(f"cannot derive GitHub slug from origin: {url}")
    return match.group(1)


def fetch_commit_statuses(commit: str) -> list[dict]:
    """Fetch GitHub commit statuses for the current git origin repository."""
    out = subprocess.check_output(
        ["gh", "api", f"repos/{origin_slug()}/commits/{commit}/status"],
        text=True,
    )
    return json.loads(out).get("statuses", [])


def self_test() -> None:
    """Validate parsing, floor selection and boundary handling."""
    sample = [
        {"context": "codecov/project", "description": "75.48% (-1.77%) compared to abc", "state": "failure"},
        {"context": "codecov/project/core-sdk", "description": "85.61% (-2.86%) compared to abc", "state": "failure"},
        {"context": "codecov/project/apps", "description": "72.18% (-9.71%) compared to abc", "state": "failure"},
        {"context": "codecov/project/media", "description": "No coverage information found on head", "state": "success"},
        {"context": "codecov/patch", "description": "Coverage not affected", "state": "success"},
    ]
    rows = parse_statuses(sample)
    assert len(rows) == 4, rows
    by_name = {r["component"]: r for r in rows}
    assert by_name["core-sdk"]["floor"] == 98.0 and not by_name["core-sdk"]["ok"]
    assert by_name["default"]["floor"] == 80.0 and not by_name["default"]["ok"]
    assert by_name["apps"]["floor"] == 80.0 and not by_name["apps"]["ok"]
    assert by_name["media"]["percent"] is None and by_name["media"]["floor"] == 80.0
    _, failures = evaluate(rows)
    assert failures == ["apps", "core-sdk", "default", "media"], failures
    passing = [
        {"context": "codecov/project/core-sdk", "description": "98.00% compared to abc"},
        {"context": "codecov/project/other", "description": "80.01% compared to abc"},
    ]
    _, ok_failures = evaluate(parse_statuses(passing))
    assert not ok_failures, ok_failures
    print("check_codecov_status.py self-test: PASS")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--commit", default="HEAD")
    parser.add_argument("--statuses-json", type=str)
    parser.add_argument("--xml-core", type=str)
    parser.add_argument("--xml-other", type=str)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args(argv)
    if args.self_test:
        self_test()
        return 0
    if args.xml_core and args.xml_other:
        report, failures = evaluate_xml(args.xml_core, args.xml_other)
        print(report)
        return 1 if failures else 0
    if args.statuses_json:
        with open(args.statuses_json, encoding="utf-8") as fh:
            statuses = json.load(fh)
    else:
        statuses = fetch_commit_statuses(args.commit)
    rows = parse_statuses(statuses)
    if not rows:
        print("No Codecov project statuses found for this commit.")
        return 1
    report, failures = evaluate(rows)
    print(report)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
