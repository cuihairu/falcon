#!/usr/bin/env python3
"""DLC-108b: SDK dependency-direction guard.

Checks the declared build dependencies of the three SDKs:
  * Falcon::download  must not depend on Falcon::connects (directly or transitively)
  * Falcon::connects  must not depend on Falcon::download / Falcon::protocols / Falcon::core
  * Falcon::scheduler must not pull in task, protocol or Qt targets

Usage:
  python3 scripts/check_sdk_dependency_direction.py --repo <repo_root>
  python3 scripts/check_sdk_dependency_direction.py --exports <install_prefix>
  python3 scripts/check_sdk_dependency_direction.py --self-test
"""
import argparse
import re
import sys
import tempfile
from pathlib import Path

LINK_RE = re.compile(
    r"target_link_libraries\s*\(\s*(falcon_[a-z0-9_]+)((?:\s+[^)]*)?)\)", re.S)
SECTION_RE = re.compile(r"\b(PUBLIC|PRIVATE|INTERFACE)\b")

# Target -> forbidden downstream targets (direct or transitive).
FORBIDDEN = {
    "falcon_download": {"Falcon::connects", "falcon_connects"},
    "falcon_connects": {"Falcon::download", "falcon_download",
                        "Falcon::protocols", "falcon_protocols",
                        "Falcon::core", "falcon_core"},
    "falcon_scheduler": {"Falcon::core", "falcon_core",
                         "Falcon::protocols", "falcon_protocols",
                         "Falcon::download", "falcon_download",
                         "Falcon::connects", "falcon_connects",
                         "Falcon::task_files", "falcon_task_files"},
}

ALIAS = {
    "Falcon::core": "falcon_core",
    "Falcon::protocols": "falcon_protocols",
    "Falcon::download": "falcon_download",
    "Falcon::connects": "falcon_connects",
    "Falcon::scheduler": "falcon_scheduler",
    "Falcon::task_files": "falcon_task_files",
}

CMAKE_GLOBS = ["libs/*/CMakeLists.txt", "CMakeLists.txt"]


def canonical(name: str) -> str:
    return ALIAS.get(name, name)


def parse_links(text: str) -> dict[str, set[str]]:
    """Map target -> declared link names (all scopes merged)."""
    graph: dict[str, set[str]] = {}
    for m in LINK_RE.finditer(text):
        target = m.group(1)
        body = SECTION_RE.sub(" ", m.group(2))
        names = {canonical(tok) for tok in body.split()
                 if tok.startswith(("Falcon::", "falcon_", "Qt"))}
        graph.setdefault(target, set()).update(names)
    return graph


def closure(graph: dict[str, set[str]], start: str) -> set[str]:
    seen: set[str] = set()
    stack = list(graph.get(start, ()))
    while stack:
        node = stack.pop()
        if node in seen:
            continue
        seen.add(node)
        stack.extend(graph.get(node, ()))
    return seen


def check_graph(graph: dict[str, set[str]]) -> list[str]:
    failures = []
    for sdk, banned in FORBIDDEN.items():
        reachable = closure(graph, sdk)
        for bad in sorted(reachable & {canonical(b) for b in banned}):
            failures.append(f"{sdk} depends on {bad} (forbidden direction)")
    if "falcon_scheduler" in graph:
        for node in sorted(closure(graph, "falcon_scheduler")):
            if node.startswith("Qt"):
                failures.append(f"falcon_scheduler pulls in {node}")
    return failures


def repo_check(repo: Path) -> list[str]:
    graph: dict[str, set[str]] = {}
    for pattern in CMAKE_GLOBS:
        for path in repo.glob(pattern):
            graph.update(parse_links(path.read_text(encoding="utf-8", errors="ignore")))
    for sdk in FORBIDDEN:
        if sdk not in graph:
            return [f"{sdk} not declared in any CMakeLists (cannot verify direction)"]
    return check_graph(graph)


def exports_check(prefix: Path) -> list[str]:
    """Read installed export files and apply the same direction rules."""
    graph: dict[str, set[str]] = {}
    files = list(prefix.glob("**/cmake/**/*.cmake"))
    if not files:
        return [f"no installed export files under {prefix}"]
    for path in files:
        graph.update(parse_links(path.read_text(encoding="utf-8", errors="ignore")))
    return check_graph(graph)


SELF_TEST_GOOD = """
add_library(falcon_core src/core.cpp)
add_library(falcon_connects src/connects.cpp)
target_link_libraries(falcon_connects PRIVATE OpenSSL::Crypto)
add_library(falcon_protocols src/p.cpp)
target_link_libraries(falcon_protocols PUBLIC Falcon::core)
add_library(falcon_download src/d.cpp)
target_link_libraries(falcon_download PUBLIC Falcon::core Falcon::protocols)
add_library(falcon_scheduler src/s.cpp)
target_link_libraries(falcon_scheduler PUBLIC Threads::Threads)
"""

SELF_TEST_BAD_DOWNLOAD = SELF_TEST_GOOD.replace(
    "target_link_libraries(falcon_download PUBLIC Falcon::core Falcon::protocols)",
    "target_link_libraries(falcon_download PUBLIC Falcon::core Falcon::protocols Falcon::connects)")

SELF_TEST_BAD_CONNECTS = SELF_TEST_GOOD.replace(
    "target_link_libraries(falcon_connects PRIVATE OpenSSL::Crypto)",
    "target_link_libraries(falcon_connects PRIVATE OpenSSL::Crypto Falcon::protocols)")

SELF_TEST_BAD_SCHEDULER = SELF_TEST_GOOD.replace(
    "target_link_libraries(falcon_scheduler PUBLIC Threads::Threads)",
    "target_link_libraries(falcon_scheduler PUBLIC Threads::Threads Qt6::Core)")


def self_test() -> int:
    cases = [
        ("clean tree", SELF_TEST_GOOD, False),
        ("download -> connects", SELF_TEST_BAD_DOWNLOAD, True),
        ("connects -> protocols", SELF_TEST_BAD_CONNECTS, True),
        ("scheduler -> Qt", SELF_TEST_BAD_SCHEDULER, True),
    ]
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        for name, text, expect_fail in cases:
            root = Path(tmp) / name.replace(" ", "_").replace(">", "to")
            libdir = root / "libs" / "sdk"
            libdir.mkdir(parents=True)
            (libdir / "CMakeLists.txt").write_text(text, encoding="utf-8")
            found = repo_check(root)
            if bool(found) != expect_fail:
                print(f"SELFTEST FAIL {name}: {found}", file=sys.stderr)
                failures += 1
            else:
                print(f"selftest ok: {name}")
    return failures


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", type=Path)
    ap.add_argument("--exports", type=Path)
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    if args.self_test:
        return 1 if self_test() else 0
    failures: list[str] = []
    if args.repo:
        failures += repo_check(args.repo.resolve())
    if args.exports:
        failures += exports_check(args.exports.resolve())
    if not args.repo and not args.exports and not args.self_test:
        ap.print_help()
        return 2
    for f in failures:
        print(f"FAIL: {f}", file=sys.stderr)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
