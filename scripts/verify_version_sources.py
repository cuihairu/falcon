#!/usr/bin/env python3
"""Verify the Falcon product version has a single source of truth.

libs/core/include/falcon/version.hpp defines FALCON_VERSION_STRING. CMake
(cmake/FalconVersion.cmake) reads it for every project(VERSION), and C++ code
derives VERSION_STRING and VERSION_USER_AGENT from the same macro. This checker
prevents a second hardcoded version (such as 0.2.0) from reappearing in
CMakeLists, CLI defaults or daemon/MCP version tests.
"""

import argparse
from pathlib import Path
import re
import sys


VERSION_MACRO = re.compile(r'^#define FALCON_VERSION_STRING "([0-9]+\.[0-9]+\.[0-9]+)"',
                           re.MULTILINE)
VERSION_CONST = re.compile(r'^constexpr int VERSION_(MAJOR|MINOR|PATCH) = (\d+);',
                           re.MULTILINE)
VERSION_STRING_CONST = re.compile(r'^constexpr const char\* VERSION_STRING = (.*);',
                                  re.MULTILINE)
VERSION_USER_AGENT = re.compile(r'^inline constexpr const char\* VERSION_USER_AGENT = (.*);',
                                re.MULTILINE)
PROJECT_VERSION = re.compile(r'^\s*VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)\s*$',
                             re.MULTILINE)
HARDCODED_UA = re.compile(r'"Falcon/[0-9]+\.[0-9]+\.[0-9]+"')


def collect_sources(repo: Path) -> dict[str, str]:
    paths = [
        "libs/core/include/falcon/version.hpp",
        "cmake/FalconVersion.cmake",
        "CMakeLists.txt",
        "apps/cli/CMakeLists.txt",
        "apps/daemon/CMakeLists.txt",
        "apps/desktop/CMakeLists.txt",
        "apps/cli/src/arg_parser.hpp",
        "apps/cli/src/config_loader.hpp",
        "apps/cli/src/config_loader.cpp",
        "apps/cli/src/main.cpp",
        "apps/cli/tests/integration/cli_main_integration_test.cpp",
        "apps/cli/tests/unit/config_loader_test.cpp",
        "apps/cli/tests/unit/config_loader_coverage_test.cpp",
        "apps/daemon/tests/mcp_server_test.cpp",
    ]
    return {relative: (repo / relative).read_text(encoding="utf-8")
            for relative in paths}


def check_sources(sources: dict[str, str]) -> list[str]:
    errors = []
    header = sources.get("libs/core/include/falcon/version.hpp", "")
    match = VERSION_MACRO.search(header)
    if match is None:
        return ["FALCON_VERSION_STRING macro not found in version.hpp"]
    version = match.group(1)
    parts = [int(part) for part in version.split(".")]

    for name, expected in zip(("MAJOR", "MINOR", "PATCH"), parts):
        found = re.search(rf'^constexpr int VERSION_{name} = (\d+);', header,
                          re.MULTILINE)
        if found is None or int(found.group(1)) != expected:
            errors.append(f"version.hpp VERSION_{name} does not match {version}")
    string_const = VERSION_STRING_CONST.search(header)
    if string_const is None or string_const.group(1).strip() != "FALCON_VERSION_STRING":
        errors.append("version.hpp VERSION_STRING must derive from FALCON_VERSION_STRING")
    ua_const = VERSION_USER_AGENT.search(header)
    if ua_const is None or ua_const.group(1).strip() != '"Falcon/" FALCON_VERSION_STRING':
        errors.append("version.hpp VERSION_USER_AGENT must derive from FALCON_VERSION_STRING")

    cmake_module = sources.get("cmake/FalconVersion.cmake", "")
    if "FALCON_VERSION_STRING" not in cmake_module:
        errors.append("cmake/FalconVersion.cmake must read FALCON_VERSION_STRING")

    for relative in ("CMakeLists.txt", "apps/cli/CMakeLists.txt",
                     "apps/daemon/CMakeLists.txt", "apps/desktop/CMakeLists.txt"):
        text = sources.get(relative, "")
        if not re.search(r"include\([^\n]*FalconVersion\.cmake\)", text):
            errors.append(f"{relative} must include FalconVersion.cmake")
        if PROJECT_VERSION.search(text):
            errors.append(f"{relative} must not hardcode project VERSION")
        if "VERSION ${FALCON_PROJECT_VERSION}" not in text:
            errors.append(f"{relative} must use VERSION ${{FALCON_PROJECT_VERSION}}")

    for relative, text in sources.items():
        if relative.endswith((".hpp", ".cpp")):
            if HARDCODED_UA.search(text):
                errors.append(f"{relative} hardcodes a Falcon/<version> user agent")
            if re.search(r'"[vV]?0\.2\.0"', text):
                errors.append(f"{relative} still hardcodes 0.2.0")
    return errors


def self_test() -> int:
    repo = Path(__file__).resolve().parent.parent
    good = collect_sources(repo)
    if check_sources(good):
        print("Version sources self-test allow failed:",
              check_sources(good), file=sys.stderr)
        return 1
    forbids = {
        "cli-version-0.2.0": ("apps/cli/CMakeLists.txt",
                              lambda s: s.replace("VERSION ${FALCON_PROJECT_VERSION}",
                                                  "VERSION 0.2.0")),
        "hardcoded-user-agent": ("apps/cli/src/arg_parser.hpp",
                                 lambda s: s.replace("falcon::VERSION_USER_AGENT",
                                                     '"Falcon/0.2.0"')),
        "header-constant-drift": ("libs/core/include/falcon/version.hpp",
                                  lambda s: s.replace("VERSION_MINOR = 1",
                                                      "VERSION_MINOR = 2")),
        "mcp-version-0.2.0": ("apps/daemon/tests/mcp_server_test.cpp",
                              lambda s: s.replace("FALCON_VERSION_STRING", '"0.2.0"')),
        "missing-cmake-module": ("apps/daemon/CMakeLists.txt",
                                 lambda s: s.replace(
                                     "include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/FalconVersion.cmake)",
                                     "")),
    }
    errors = 0
    for name, (relative, mutate) in forbids.items():
        payload = dict(good)
        payload[relative] = mutate(payload[relative])
        if not check_sources(payload):
            print(f"Version sources self-test forbid '{name}' not detected",
                  file=sys.stderr)
            errors += 1
    if not errors:
        print("Version sources checker self-test: allow 1/1, "
              f"forbid {len(forbids)}/{len(forbids)}")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=Path)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        return 1 if self_test() else 0
    if args.repo is None:
        parser.error("specify --repo or --self-test")
    failures = check_sources(collect_sources(args.repo.resolve()))
    for failure in failures:
        print("Version sources:", failure, file=sys.stderr)
    if not failures:
        print("Version sources: clean")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
