#!/usr/bin/env python3
"""Guard the Desktop Application (Qt6) CI build fan-out and step timeout.

Both Linux and macOS desktop jobs configure CMake with the Unix Makefiles
generator. An unbounded `cmake --build --parallel` expands to `make -j` with
no job limit and launches every translation unit at once, which OOM-killed the
Linux runner and stalled the macos-15 runner until the Build step timed out.
This checker verifies that both Unix runners use a bounded job count and that
the Build step has enough headroom for a capped cold build.
"""

import argparse
from pathlib import Path
import re
import sys


CAP_PATTERN = re.compile(
    r'if\s*\[\s*"\$\{\{\s*runner\.os\s*\}\}"\s*=\s*"(?P<os>[^"]+)"\s*\]\s*;'
    r'\s*then\s+PAR="--parallel\s+(?P<jobs>\d+)"\s*;\s*fi')
TIMEOUT_PATTERN = re.compile(r'^\s*timeout-minutes:\s*(\d+)\s*$', re.MULTILINE)
MAX_UNIX_JOBS = 3
MIN_TIMEOUT_MINUTES = 45


def extract_build_step(text: str) -> str | None:
    # Locate the Desktop Application job's Build step without requiring PyYAML.
    lines = text.splitlines()
    for index, line in enumerate(lines):
        if line.strip() != "- name: Build":
            continue
        block = [line]
        for following in lines[index + 1:]:
            if re.match(r"^\s*-\s+name:|^\s*-\s+uses:", following):
                break
            if following.strip() and not following.startswith(" "):
                break
            block.append(following)
        joined = "\n".join(block)
        if 'cmake --build "${{ github.workspace }}/build-desktop"' in joined:
            return joined
    return None


def check_text(text: str) -> list[str]:
    step = extract_build_step(text)
    if step is None:
        return ["desktop Build step with build-desktop cmake --build command not found"]

    errors = []
    timeout = TIMEOUT_PATTERN.search(step)
    if timeout is None:
        errors.append("desktop Build step has no timeout-minutes")
    elif int(timeout.group(1)) < MIN_TIMEOUT_MINUTES:
        errors.append(
            f"desktop Build timeout {timeout.group(1)}m is below "
            f"{MIN_TIMEOUT_MINUTES}m")

    if 'PAR="--parallel"' not in step:
        errors.append('desktop Build step must start with PAR="--parallel"')

    caps = {}
    for match in CAP_PATTERN.finditer(step):
        caps[match.group("os")] = int(match.group("jobs"))

    for os_name in ("Linux", "macOS"):
        jobs = caps.get(os_name)
        if jobs is None:
            errors.append(f"{os_name} desktop Build has no --parallel job cap")
        elif not 1 <= jobs <= MAX_UNIX_JOBS:
            errors.append(
                f"{os_name} desktop Build cap {jobs} is outside 1..{MAX_UNIX_JOBS}")

    if "cmake --build" in step and "$PAR" not in step:
        errors.append("desktop Build cmake --build command ignores $PAR")
    return errors


GOOD_STEP = """\
      - name: Build
        timeout-minutes: 45
        shell: bash
        run: |
          PAR="--parallel"
          if [ "${{ runner.os }}" = "Linux" ]; then PAR="--parallel 2"; fi
          if [ "${{ runner.os }}" = "macOS" ]; then PAR="--parallel 2"; fi
          cmake --build "${{ github.workspace }}/build-desktop" --config Release $PAR
"""

SELF_TEST_BAD = {
    "unbounded-macos": lambda s: s.replace(
        'if [ "${{ runner.os }}" = "macOS" ]; then PAR="--parallel 2"; fi\n', ""),
    "unbounded-linux": lambda s: s.replace(
        'if [ "${{ runner.os }}" = "Linux" ]; then PAR="--parallel 2"; fi\n', ""),
    "macos-too-wide": lambda s: s.replace(
        '"macOS" ]; then PAR="--parallel 2"', '"macOS" ]; then PAR="--parallel 6"'),
    "short-timeout": lambda s: s.replace("timeout-minutes: 45", "timeout-minutes: 30"),
    "ignore-par": lambda s: s.replace("--config Release $PAR", "--config Release"),
    "missing-build": lambda s: s.replace(
        'cmake --build "${{ github.workspace }}/build-desktop" --config Release $PAR',
        'cmake --build "${{ github.workspace }}/build-other" --config Release $PAR'),
}


def self_test() -> int:
    if check_text(GOOD_STEP):
        print("Desktop build parallelism self-test allow failed", file=sys.stderr)
        return 1
    errors = 0
    for name, mutate in SELF_TEST_BAD.items():
        if not check_text(mutate(GOOD_STEP)):
            print(f"Desktop build parallelism self-test forbid '{name}' not detected",
                  file=sys.stderr)
            errors += 1
    if not errors:
        print("Desktop build parallelism checker self-test: allow 1/1, "
              f"forbid {len(SELF_TEST_BAD)}/{len(SELF_TEST_BAD)}")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--workflow", type=Path)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        return 1 if self_test() else 0
    if args.workflow is None:
        parser.error("specify --workflow or --self-test")
    failures = check_text(args.workflow.read_text(encoding="utf-8"))
    for failure in failures:
        print("Desktop build parallelism:", failure, file=sys.stderr)
    if not failures:
        print("Desktop build parallelism: clean")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
