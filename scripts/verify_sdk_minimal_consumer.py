#!/usr/bin/env python3
"""MOB-001: SDK dependency boundary and platform support matrix guard.

Checks the standalone minimal HTTP consumer (examples/sdk_minimal_http), the
resolved CMake interface link closure it emits, and the honest platform matrix
in docs/design/sdk-platform-matrix.zh.md.

Usage:
  python3 scripts/verify_sdk_minimal_consumer.py --self-test
  python3 scripts/verify_sdk_minimal_consumer.py --repo <root>
  python3 scripts/verify_sdk_minimal_consumer.py --closure <sdk_link_closure.txt>
"""
import argparse
import re
import sys
from pathlib import Path

FORBIDDEN_CLOSURE = (
    "Qt6", "falcon_desktop", "falcon-desktop", "falcon_daemon", "falcon-daemon",
    "falcon_connects", "Falcon::connects", "falcon_account", "falcon_swarm",
    "Falcon::account_client", "Falcon::swarm_client",
    "falcon_task_files", "Falcon::task_files",
    "falcon_drives", "Falcon::drives",
)
REQUIRED_CLOSURE = ("Falcon::download", "Falcon::core", "Falcon::protocols",
                    "Falcon::scheduler")
REQUIRED_MATRIX_PLATFORMS = ("Windows", "Linux", "macOS", "Android", "iOS", "HarmonyOS")
REQUIRED_MATRIX_COLUMNS = ("目标架构", "最低系统/工具链", "构建已验证", "运行已验证", "未验证项")
INTERNAL_HEADER_PREFIXES = ("falcon/daemon/", "falcon/rpc/", "falcon/drives/",
                            "falcon/connects/", "falconnects/")


def check_closure_text(text: str) -> list[str]:
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    errors: list[str] = []
    for bad in FORBIDDEN_CLOSURE:
        hits = [line for line in lines if bad in line]
        if hits:
            errors.append(f"forbidden SDK closure target {bad}: {hits}")
    for need in REQUIRED_CLOSURE:
        if need not in lines:
            errors.append(f"required SDK closure target missing: {need}")
    return errors


def check_consumer(cmake_txt: str, main_cpp: str) -> list[str]:
    errors: list[str] = []
    if "find_package(Falcon CONFIG REQUIRED)" not in cmake_txt:
        errors.append("consumer must use find_package(Falcon CONFIG REQUIRED)")
    links = re.findall(r"target_link_libraries\s*\([^)]*\)", cmake_txt, re.S)
    linked: list[str] = []
    for stmt in links:
        body = stmt.rsplit(")", 1)[0]
        body = body.split("PRIVATE", 1)[-1] if "PRIVATE" in body else ""
        linked.extend(body.split())
    if linked != ["Falcon::download"]:
        errors.append(f"consumer must link only Falcon::download (PRIVATE): {links}")
    if "sdk_link_closure.txt" not in cmake_txt:
        errors.append("consumer must emit sdk_link_closure.txt")
    includes = re.findall(r'#include\s*[<"]([^>"]+)[>"]', main_cpp)
    std_headers = {"chrono", "exception", "iostream", "string", "vector"}
    bad_headers = [inc for inc in includes
                   if inc.startswith(INTERNAL_HEADER_PREFIXES)
                   or (not inc.startswith("falcon/") and inc not in std_headers)]
    if bad_headers:
        errors.append(f"consumer includes non-public/non-std headers: {bad_headers}")
    for need in ("create_download_engine", "get_supported_protocols",
                 "add_task", "discard_unstarted_task"):
        if need not in main_cpp:
            errors.append(f"consumer missing SDK exercise: {need}")
    return errors


def check_matrix(doc: str) -> list[str]:
    errors: list[str] = []
    for column in REQUIRED_MATRIX_COLUMNS:
        if column not in doc:
            errors.append(f"platform matrix missing column: {column}")
    for platform in REQUIRED_MATRIX_PLATFORMS:
        if not re.search(r"^\|\s*" + platform + r"\s*\|", doc, re.M):
            errors.append(f"platform matrix missing row: {platform}")
    if "❌ 未验证" not in doc:
        errors.append("matrix must mark toolchains absent locally as 未验证")
    for guard in ("check_sdk_dependency_direction.py",
                  "check_cmake_dependency_direction.py",
                  "verify_sdk_minimal_consumer.py"):
        if guard not in doc:
            errors.append(f"matrix must reference guard {guard}")
    return errors


def repo_check(repo: Path) -> list[str]:
    files = {
        "cmake": repo / "examples/sdk_minimal_http/CMakeLists.txt",
        "main": repo / "examples/sdk_minimal_http/main.cpp",
        "matrix": repo / "docs/design/sdk-platform-matrix.zh.md",
    }
    for path in files.values():
        if not path.is_file():
            return [f"missing {path}"]
    return (check_consumer(files["cmake"].read_text(encoding="utf-8"),
                           files["main"].read_text(encoding="utf-8"))
            + check_matrix(files["matrix"].read_text(encoding="utf-8")))


SELF_TEST_GOOD_CLOSURE = ("Falcon::download\nFalcon::core\nFalcon::protocols\n"
                          "Falcon::scheduler\nCURL::libcurl\n")
SELF_TEST_GOOD_CMAKE = """cmake_minimum_required(VERSION 3.15)
find_package(Falcon CONFIG REQUIRED)
add_executable(sdk_minimal_http main.cpp)
target_link_libraries(sdk_minimal_http PRIVATE Falcon::download)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/sdk_link_closure.txt" "${_closure_text}\\n")
"""
SELF_TEST_GOOD_MAIN = """#include <falcon/download.hpp>
#include <chrono>
#include <exception>
#include <iostream>
#include <string>
#include <vector>
int main() {
  auto engine = falcon::create_download_engine();
  engine->get_supported_protocols();
  engine->add_task("http://127.0.0.1:1/a");
  engine->discard_unstarted_task(1);
}
"""
SELF_TEST_GOOD_MATRIX = """# 矩阵
| 平台 | 目标架构 | 最低系统/工具链 | 构建已验证 | 运行已验证 | 未验证项 |
|---|---|---|---|---|---|
| Windows | x86_64 | Win10 | ✅ | ✅ | ARM64 |
| Linux | x86_64 | Ubuntu 22.04 | ✅ | ✅ | ARM64 |
| macOS | arm64 | macOS 12 | ⚠ | ❌ 未验证 | 签名 |
| Android | arm64-v8a | API 24 | ❌ 未验证 | ❌ 未验证 | AAR |
| iOS | arm64 | iOS 15 | ❌ 未验证 | ❌ 未验证 | XCFramework |
| HarmonyOS | arm64-v8a | API 10 | ❌ 未验证 | ❌ 未验证 | HAR |
守卫：check_sdk_dependency_direction.py / check_cmake_dependency_direction.py / verify_sdk_minimal_consumer.py
"""


def self_test() -> int:
    if check_closure_text(SELF_TEST_GOOD_CLOSURE):
        print("MOB-001 selftest allow (closure) failed", file=sys.stderr)
        return 1
    if check_consumer(SELF_TEST_GOOD_CMAKE, SELF_TEST_GOOD_MAIN):
        print("MOB-001 selftest allow (consumer) failed", file=sys.stderr)
        return 1
    if check_matrix(SELF_TEST_GOOD_MATRIX):
        print("MOB-001 selftest allow (matrix) failed", file=sys.stderr)
        return 1
    bad_closure = {
        "Qt in closure": SELF_TEST_GOOD_CLOSURE + "Qt6::Core\n",
        "daemon in closure": SELF_TEST_GOOD_CLOSURE + "falcon_daemon_core\n",
        "connects in closure": SELF_TEST_GOOD_CLOSURE + "Falcon::connects\n",
        "missing core": "Falcon::download\nFalcon::protocols\n",
    }
    bad_consumer = {
        "internal include": (SELF_TEST_GOOD_CMAKE,
                             SELF_TEST_GOOD_MAIN.replace("#include <falcon/download.hpp>",
                                                         "#include <falcon/daemon/daemon.hpp>")),
        "extra link": (SELF_TEST_GOOD_CMAKE.replace(
            "PRIVATE Falcon::download)", "PRIVATE Falcon::download Qt6::Widgets)"),
                       SELF_TEST_GOOD_MAIN),
    }
    bad_matrix = {
        "missing HarmonyOS": SELF_TEST_GOOD_MATRIX.replace(
            "| HarmonyOS | arm64-v8a | API 10 | ❌ 未验证 | ❌ 未验证 | HAR |\n", ""),
        "false verified": SELF_TEST_GOOD_MATRIX.replace("❌ 未验证", "✅ 已验证"),
    }
    errors = 0
    for name, text in bad_closure.items():
        if not check_closure_text(text):
            print(f"MOB-001 selftest forbid '{name}' not detected", file=sys.stderr)
            errors += 1
    for name, (cmake_txt, main_cpp) in bad_consumer.items():
        if not check_consumer(cmake_txt, main_cpp):
            print(f"MOB-001 selftest forbid '{name}' not detected", file=sys.stderr)
            errors += 1
    for name, text in bad_matrix.items():
        if not check_matrix(text):
            print(f"MOB-001 selftest forbid '{name}' not detected", file=sys.stderr)
            errors += 1
    total = len(bad_closure) + len(bad_consumer) + len(bad_matrix)
    if not errors:
        print("MOB-001 checker self-test: allow 3/3, forbid %d/%d" % (total, total))
    return errors


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", type=Path)
    ap.add_argument("--closure", type=Path)
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    failures: list[str] = []
    if args.self_test:
        return 1 if self_test() else 0
    if args.repo:
        failures += repo_check(args.repo.resolve())
    if args.closure:
        failures += check_closure_text(args.closure.resolve().read_text(encoding="utf-8"))
    if not args.repo and not args.closure:
        ap.error("specify --repo, --closure or --self-test")
    for f in failures:
        print("MOB-001:", f, file=sys.stderr)
    if not failures:
        print("MOB-001 SDK minimal consumer boundary: clean")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
