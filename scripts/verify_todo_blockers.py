#!/usr/bin/env python3
"""Guard todo.md / features.md archival and honest blocker annotations.

Every unchecked top-level task in todo.md must carry an explicit
`【blocked：理由】` or `【deferred：理由】` marker, and completed task IDs
must live in features.md rather than todo.md.

Usage:
  python3 scripts/verify_todo_blockers.py --repo <root>
  python3 scripts/verify_todo_blockers.py --repo <root> --self-test
"""
from __future__ import annotations

import argparse
import pathlib
import re
import sys

TODO = pathlib.Path("todo.md")
FEATURES = pathlib.Path("features.md")
MARKER = re.compile(r"^-\s+\[([ xX])\]\s+(\S+)\b(.*)$")
CANONICAL_ID = re.compile(r"^[A-Z][A-Z0-9-]*\d[A-Za-z0-9]*$")
STATUS = re.compile(r"【(blocked|deferred)：([^】]+)】")
REQUIRED_ARCHIVED = tuple(f"UI-UX-{n:03d}" for n in range(1, 11))


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def check(files: dict[pathlib.Path, str]) -> dict[str, int]:
    todo_lines = files[TODO].splitlines()
    feature_lines = files[FEATURES].splitlines()

    open_ids: set[str] = set()
    canonical_open: set[str] = set()
    checked_todo: list[str] = []
    archived: set[str] = set()
    duplicate_archived: list[str] = []

    for line in todo_lines:
        match = MARKER.match(line)
        if not match:
            continue
        state, task_id, rest = match.group(1), match.group(2), match.group(3)
        require(task_id not in open_ids, f"duplicate todo entry: {task_id}")
        open_ids.add(task_id)
        if CANONICAL_ID.match(task_id):
            canonical_open.add(task_id)
        if state.lower() == "x":
            checked_todo.append(task_id)
            continue
        status = STATUS.search(rest)
        require(status is not None, f"unchecked task {task_id} lacks blocked/deferred marker")
        require(len(status.group(2).strip()) >= 4,
                f"unchecked task {task_id} has empty blocker reason")

    for line in feature_lines:
        match = MARKER.match(line)
        if not match or match.group(1).lower() != "x":
            continue
        task_id = match.group(2)
        if not CANONICAL_ID.match(task_id):
            continue
        if task_id in archived:
            duplicate_archived.append(task_id)
        archived.add(task_id)

    require(not checked_todo, f"completed tasks must be archived to features.md: {checked_todo}")
    require(len(open_ids) > 0, "todo.md must not be emptied without completing every task")
    require(not (canonical_open & archived),
            f"tasks present in both todo.md and features.md: {sorted(canonical_open & archived)}")
    require(not duplicate_archived,
            f"duplicate completed entries in features.md: {duplicate_archived}")
    for task_id in REQUIRED_ARCHIVED:
        require(task_id in archived, f"features.md missing archived {task_id}")

    return {"open": len(open_ids), "archived": len(archived)}


def load_repo(repo: pathlib.Path) -> dict[pathlib.Path, str]:
    return {p: (repo / p).read_text(encoding="utf-8") for p in (TODO, FEATURES)}


def self_test(repo: pathlib.Path) -> None:
    base = load_repo(repo)
    stats = check(base)  # allow: real repo must pass

    demo_todo = (
        "# Falcon 未完成待办\n"
        "- [ ] AAA-001 [P1]【blocked：需要目标真机】示例\n"
        "- [ ] AAA-002 [P2]【deferred：触发条件未满足】示例\n"
    )
    demo_features = (
        "# Falcon 已完成\n"
        + "".join(f"- [x] {tid} [P2] 已完成\n" for tid in REQUIRED_ARCHIVED)
    )
    sample = {TODO: demo_todo, FEATURES: demo_features}
    check(sample)

    mutations = [
        (TODO, demo_todo.replace("【blocked：需要目标真机】", "")),
        (TODO, demo_todo.replace("【blocked：需要目标真机】", "【blocked：】")),
        (TODO, demo_todo.replace("- [ ] AAA-001", "- [x] AAA-001")),
        (FEATURES, demo_features.replace("- [x] UI-UX-010", "- [x] AAA-001\n- [x] UI-UX-010")),
        (FEATURES, demo_features.replace("- [x] UI-UX-010 [P2] 已完成", "- [x] UI-UX-009 [P2] 已完成")),
    ]
    for index, (path, mutated) in enumerate(mutations, 1):
        candidate = dict(sample)
        candidate[path] = mutated
        try:
            check(candidate)
        except AssertionError:
            continue
        raise AssertionError(f"forbid: mutation #{index} of {path} was not detected")
    print(f"TODO blocker guard self-test: allow 2/2, forbid {len(mutations)}/{len(mutations)} OK "
          f"(repo open={stats['open']}, archived={stats['archived']})")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=pathlib.Path,
                        default=pathlib.Path(__file__).resolve().parent.parent)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    try:
        if args.self_test:
            self_test(args.repo)
        else:
            stats = check(load_repo(args.repo))
            print(f"TODO blocker guard: OK (open={stats['open']}, archived={stats['archived']}, "
                  "all unchecked tasks explicitly blocked/deferred)")
    except (AssertionError, FileNotFoundError) as exc:
        print(f"TODO blocker guard FAIL: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
