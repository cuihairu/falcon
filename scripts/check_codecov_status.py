#!/usr/bin/env python3
"""Report latest Codecov commit statuses against the 98% / 80% coverage floors.

Core libraries and SDK (libs/** components) must be >= 98%; every other
first-party component (apps/**) must be >= 80%. Reads the GitHub commit status
API used by Codecov, so it works without a Codecov API token.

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

CORE_COMPONENTS = {
    "core", "protocols", "storage", "drives", "media", "connects",
    "common", "scheduler", "download", "task_files",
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


def fetch_commit_statuses(commit: str) -> list[dict]:
    """Fetch GitHub commit statuses for the current git origin repository."""
    slug = subprocess.check_output(
        ["gh", "repo", "view", "--json", "nameWithOwner", "-q", ".nameWithOwner"],
        text=True,
    ).strip()
    out = subprocess.check_output(
        ["gh", "api", f"repos/{slug}/commits/{commit}/status"],
        text=True,
    )
    return json.loads(out).get("statuses", [])


def self_test() -> None:
    """Validate parsing, floor selection and boundary handling."""
    sample = [
        {"context": "codecov/project", "description": "75.48% (-1.77%) compared to abc", "state": "failure"},
        {"context": "codecov/project/core", "description": "85.61% (-2.86%) compared to abc", "state": "failure"},
        {"context": "codecov/project/apps", "description": "72.18% (-9.71%) compared to abc", "state": "failure"},
        {"context": "codecov/project/media", "description": "No coverage information found on head", "state": "success"},
        {"context": "codecov/patch", "description": "Coverage not affected", "state": "success"},
    ]
    rows = parse_statuses(sample)
    assert len(rows) == 4, rows
    by_name = {r["component"]: r for r in rows}
    assert by_name["core"]["floor"] == 98.0 and not by_name["core"]["ok"]
    assert by_name["default"]["floor"] == 80.0 and not by_name["default"]["ok"]
    assert by_name["apps"]["floor"] == 80.0 and not by_name["apps"]["ok"]
    assert by_name["media"]["percent"] is None and not by_name["media"]["ok"]
    _, failures = evaluate(rows)
    assert failures == ["apps", "core", "default", "media"], failures
    passing = [
        {"context": "codecov/project/core", "description": "98.00% compared to abc"},
        {"context": "codecov/project/apps", "description": "80.01% compared to abc"},
    ]
    _, ok_failures = evaluate(parse_statuses(passing))
    assert not ok_failures, ok_failures
    print("check_codecov_status.py self-test: PASS")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--commit", default="HEAD")
    parser.add_argument("--statuses-json", type=str)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args(argv)
    if args.self_test:
        self_test()
        return 0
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
