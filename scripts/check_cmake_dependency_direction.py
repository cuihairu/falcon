#!/usr/bin/env python3
"""ARCH-027: CMake module dependency direction guard.

Parses declared target_link_libraries() across libs/*/CMakeLists.txt and the
root build script, then checks the module direction rules against direct and
transitive dependencies.

Usage:
  python3 scripts/check_cmake_dependency_direction.py --repo <root>
  python3 scripts/check_cmake_dependency_direction.py --self-test
"""
import argparse
import re
import sys
import tempfile
from pathlib import Path

LINK_RE = re.compile(
    r"target_link_libraries\s*\(\s*([A-Za-z0-9_:+-]+)((?:\s+[^)]*)?)\)", re.S)
SECTION_RE = re.compile(r"\b(PUBLIC|PRIVATE|INTERFACE)\b")

ALIAS = {
    "Falcon::core": "falcon_core",
    "Falcon::protocols": "falcon_protocols",
    "Falcon::download": "falcon_download",
    "Falcon::connects": "falcon_connects",
    "Falcon::scheduler": "falcon_scheduler",
    "Falcon::task_files": "falcon_task_files",
    "Falcon::ws_protocol": "falcon_ws_protocol",
    "Falcon::daemon_core": "falcon_daemon_core",
    "Falcon::rpc_client": "falcon_daemon_rpc_client",
    "Falcon::account_client": "falcon_account_device_client",
    "Falcon::swarm_client": "falcon_swarm_client",
}

# Target -> forbidden dependency tokens (direct or transitive).
FORBIDDEN = {
    "falcon_core": {
        "CURL::libcurl", "SQLite::SQLite3", "SQLite3::SQLite3",
        "Qt6::Core", "Qt6::Widgets", "falcon_drives", "falcon_connects",
        "falcon_daemon_core", "falcon_daemon_rpc", "falcon_daemon_rpc_client",
    },
    "falcon_connects": {
        "falcon_core", "falcon_protocols", "falcon_download",
        "Qt6::Core", "Qt6::Widgets", "falcon_daemon_core",
    },
    "falcon_scheduler": {
        "falcon_core", "falcon_protocols", "falcon_download",
        "falcon_connects", "falcon_task_files", "Qt6::Core", "Qt6::Widgets",
    },
    "falcon_ws_protocol": {
        "falcon_core", "CURL::libcurl", "Qt6::Core", "Qt6::Widgets",
    },
    "falcon_daemon_core": {
        "falcon_drives", "Qt6::Core", "Qt6::Widgets",
    },
    "falcon_task_files": {
        "Qt6::Core", "Qt6::Widgets", "falcon_daemon_rpc",
    },
    "falcon_account_device_client": {
        "Qt6::Core", "Qt6::Widgets", "falcon_drives", "falcon_daemon_rpc",
    },
    "falcon_swarm_client": {
        "Qt6::Core", "Qt6::Widgets", "falcon_drives", "falcon_daemon_rpc",
    },
}


def canonical(name: str) -> str:
    return ALIAS.get(name, name)


def parse_links(text: str) -> dict[str, set[str]]:
    graph: dict[str, set[str]] = {}
    for match in LINK_RE.finditer(text):
        target = canonical(match.group(1))
        body = SECTION_RE.sub(" ", match.group(2))
        names = set()
        for token in body.split():
            token = token.strip("()")
            if token.startswith(("Falcon::", "falcon_", "Qt", "CURL::", "SQLite")):
                names.add(canonical(token))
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
    failures: list[str] = []
    for target, banned in FORBIDDEN.items():
        reachable = closure(graph, target)
        for bad in sorted(reachable & {canonical(b) for b in banned}):
            failures.append(f"{target} -> {bad} (forbidden dependency direction)")
    return failures


def repo_check(root: Path) -> list[str]:
    graph: dict[str, set[str]] = {}
    for path in sorted(root.glob("libs/*/CMakeLists.txt")) + [root / "CMakeLists.txt"]:
        if path.is_file():
            graph.update(parse_links(path.read_text(encoding="utf-8", errors="ignore")))
    return check_graph(graph)


SELF_TEST_GOOD = """
add_library(falcon_core src/core.cpp)
target_link_libraries(falcon_core PUBLIC Threads::Threads Falcon::scheduler)
add_library(falcon_scheduler src/s.cpp)
add_library(falcon_connects src/c.cpp)
target_link_libraries(falcon_connects PRIVATE OpenSSL::Crypto)
add_library(falcon_ws_protocol src/ws.cpp)
add_library(falcon_daemon_core src/dc.cpp)
target_link_libraries(falcon_daemon_core PUBLIC Falcon::core)
add_library(falcon_task_files src/tf.cpp)
target_link_libraries(falcon_task_files PUBLIC Falcon::core)
add_library(falcon_account_device_client src/ac.cpp)
add_library(falcon_swarm_client src/sc.cpp)
target_link_libraries(falcon_swarm_client PUBLIC falcon_ws_protocol)
"""

SELF_TEST_FORBID = [
    ("core -> curl",
     SELF_TEST_GOOD.replace("target_link_libraries(falcon_core PUBLIC Threads::Threads Falcon::scheduler)",
                            "target_link_libraries(falcon_core PUBLIC CURL::libcurl)")),
    ("core -> Qt transitive",
     SELF_TEST_GOOD.replace("add_library(falcon_scheduler src/s.cpp)",
                            "add_library(falcon_scheduler src/s.cpp)\ntarget_link_libraries(falcon_scheduler PUBLIC Qt6::Core)")),
    ("clients -> Qt",
     SELF_TEST_GOOD + "\ntarget_link_libraries(falcon_swarm_client PRIVATE Qt6::Widgets)\n"),
    ("daemon_core -> drives alias",
     SELF_TEST_GOOD.replace("target_link_libraries(falcon_daemon_core PUBLIC Falcon::core)",
                            "target_link_libraries(falcon_daemon_core PUBLIC Falcon::core falcon_drives)")),
]


def self_test() -> int:
    errors = 0
    with tempfile.TemporaryDirectory() as td:
        root = Path(td)
        (root / "libs" / "sdk").mkdir(parents=True)
        (root / "CMakeLists.txt").write_text("", encoding="utf-8")
        (root / "libs" / "sdk" / "CMakeLists.txt").write_text(SELF_TEST_GOOD, encoding="utf-8")
        found = repo_check(root)
        if found:
            print("ARCH-027 selftest allow failed:", found, file=sys.stderr)
            errors += 1
        for name, text in SELF_TEST_FORBID:
            (root / "libs" / "sdk" / "CMakeLists.txt").write_text(text, encoding="utf-8")
            found = repo_check(root)
            if not found:
                print(f"ARCH-027 selftest forbid '{name}' not detected", file=sys.stderr)
                errors += 1
        (root / "libs" / "sdk" / "CMakeLists.txt").write_text(SELF_TEST_GOOD, encoding="utf-8")
    if not errors:
        print("ARCH-027 checker self-test: allow 1/1, forbid %d/%d" %
              (len(SELF_TEST_FORBID), len(SELF_TEST_FORBID)))
    return errors


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", type=Path)
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    if args.self_test:
        return 1 if self_test() else 0
    if not args.repo:
        ap.error("specify --repo or --self-test")
    failures = repo_check(args.repo.resolve())
    for f in failures:
        print("ARCH-027:", f, file=sys.stderr)
    if not failures:
        print("ARCH-027 CMake dependency direction: clean")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
