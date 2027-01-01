#!/usr/bin/env python3
"""Guard CI Unix build fan-out and step timeouts in cmake-multi-platform.yml.

Both the main build matrix and the Desktop Application (Qt6) job configure
CMake with the Unix Makefiles generator. An unbounded `cmake --build --parallel`
expands to `make -j` with no job limit and launches every translation unit at
once. That OOM-killed the Linux runner (48394908670), stalled the macos-15
runner until the Build step timed out (52872780144, 53068495585), and caused a
runner shutdown with exit code 143 on Ubuntu Release GCC (53087503559).
This checker verifies bounded job counts on both Unix jobs and enough timeout
headroom for a capped cold build.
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
MIN_DESKTOP_TIMEOUT_MINUTES = 45
MIN_MAIN_TIMEOUT_MINUTES = 40


def extract_build_step(text: str, marker: str) -> str | None:
    # Locate a Build step by its cmake --build target without requiring PyYAML.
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
        if marker in joined:
            return joined
    return None


def check_step(label: str, step: str | None, min_timeout: int) -> list[str]:
    if step is None:
        return [f"{label} Build step with cmake --build command not found"]

    errors = []
    timeout = TIMEOUT_PATTERN.search(step)
    if timeout is None:
        errors.append(f"{label} Build step has no timeout-minutes")
    elif int(timeout.group(1)) < min_timeout:
        errors.append(
            f"{label} Build timeout {timeout.group(1)}m is below {min_timeout}m")

    if 'PAR="--parallel"' not in step:
        errors.append(f'{label} Build step must start with PAR="--parallel"')

    caps = {}
    for match in CAP_PATTERN.finditer(step):
        caps[match.group("os")] = int(match.group("jobs"))

    for os_name in ("Linux", "macOS"):
        jobs = caps.get(os_name)
        if jobs is None:
            errors.append(f"{os_name} {label} Build has no --parallel job cap")
        elif not 1 <= jobs <= MAX_UNIX_JOBS:
            errors.append(
                f"{os_name} {label} Build cap {jobs} is outside 1..{MAX_UNIX_JOBS}")

    if "cmake --build" in step and "$PAR" not in step:
        errors.append(f"{label} Build cmake --build command ignores $PAR")
    return errors


def check_text(text: str) -> list[str]:
    desktop = extract_build_step(
        text, 'cmake --build "${{ github.workspace }}/build-desktop"')
    main = extract_build_step(
        text,
        'cmake --build "${{ steps.strings.outputs.build-output-dir }}"')
    return (
        check_step("desktop", desktop, MIN_DESKTOP_TIMEOUT_MINUTES)
        + check_step("main", main, MIN_MAIN_TIMEOUT_MINUTES)
    )


GOOD_STEPS = """\
      - name: Build
        timeout-minutes: 40
        shell: bash
        run: |
          PAR="--parallel"
          if [ "${{ runner.os }}" = "Linux" ]; then PAR="--parallel 2"; fi
          if [ "${{ runner.os }}" = "macOS" ]; then PAR="--parallel 2"; fi
          cmake --build "${{ steps.strings.outputs.build-output-dir }}" --config "${{ matrix.build_type }}" $PAR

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
    "desktop-unbounded-macos": lambda s: s.replace(
        'if [ "${{ runner.os }}" = "macOS" ]; then PAR="--parallel 2"; fi\n'
        '          cmake --build "${{ github.workspace }}/build-desktop"',
        'cmake --build "${{ github.workspace }}/build-desktop"'),
    "desktop-unbounded-linux": lambda s: s.replace(
        'if [ "${{ runner.os }}" = "Linux" ]; then PAR="--parallel 2"; fi\n'
        '          if [ "${{ runner.os }}" = "macOS" ]; then PAR="--parallel 2"; fi\n'
        '          cmake --build "${{ github.workspace }}/build-desktop"',
        'cmake --build "${{ github.workspace }}/build-desktop"'),
    "desktop-macos-too-wide": lambda s: s.replace(
        '"macOS" ]; then PAR="--parallel 2"; fi\n'
        '          cmake --build "${{ github.workspace }}/build-desktop"',
        '"macOS" ]; then PAR="--parallel 6"; fi\n'
        '          cmake --build "${{ github.workspace }}/build-desktop"'),
    "desktop-short-timeout": lambda s: s.replace(
        "timeout-minutes: 45", "timeout-minutes: 30"),
    "desktop-ignore-par": lambda s: s.replace(
        "--config Release $PAR", "--config Release"),
    "desktop-missing-build": lambda s: s.replace(
        'cmake --build "${{ github.workspace }}/build-desktop" --config Release $PAR',
        'cmake --build "${{ github.workspace }}/build-other" --config Release $PAR'),
    "main-linux-unbounded": lambda s: s.replace(
        'if [ "${{ runner.os }}" = "Linux" ]; then PAR="--parallel 2"; fi\n'
        '          if [ "${{ runner.os }}" = "macOS" ]; then PAR="--parallel 2"; fi\n'
        '          cmake --build "${{ steps.strings.outputs.build-output-dir }}"',
        'cmake --build "${{ steps.strings.outputs.build-output-dir }}"'),
    "main-macos-too-wide": lambda s: s.replace(
        '"macOS" ]; then PAR="--parallel 2"; fi\n'
        '          cmake --build "${{ steps.strings.outputs.build-output-dir }}"',
        '"macOS" ]; then PAR="--parallel 8"; fi\n'
        '          cmake --build "${{ steps.strings.outputs.build-output-dir }}"'),
    "main-short-timeout": lambda s: s.replace(
        "timeout-minutes: 40", "timeout-minutes: 20"),
    "main-ignore-par": lambda s: s.replace(
        '--config "${{ matrix.build_type }}" $PAR',
        '--config "${{ matrix.build_type }}"'),
}


def self_test() -> int:
    if check_text(GOOD_STEPS):
        print("Build parallelism self-test allow failed:",
              check_text(GOOD_STEPS), file=sys.stderr)
        return 1
    errors = 0
    for name, mutate in SELF_TEST_BAD.items():
        if not check_text(mutate(GOOD_STEPS)):
            print(f"Build parallelism self-test forbid '{name}' not detected",
                  file=sys.stderr)
            errors += 1
    if not errors:
        print("Build parallelism checker self-test: allow 1/1, "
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
        print("Build parallelism:", failure, file=sys.stderr)
    if not failures:
        print("Build parallelism: clean")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
