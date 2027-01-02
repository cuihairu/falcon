#!/usr/bin/env python3
"""Align codecov.yml ignore entries with the files instrumented in CI.

Codecov treats any tracked source file absent from the uploaded coverage
report as 0% covered. The Linux coverage build only instruments the files
compiled by gcovr; declaration-only headers, CMake files and platform-gated
sources are outside that measurement scope. This script writes the exact
complement of the two CI Cobertura XML file lists into codecov.yml's ignore
section so Codecov and gcovr report the same compiled-line denominator.

Usage:
  python3 scripts/align_codecov_scope.py --xml-core core.xml --xml-other other.xml [--write]
"""
import argparse
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

BASE_IGNORE = [
    "**/tests/**",
    "**/build/**",
    "third_party/**",
    "examples/**",
    "docs/**",
    "apps/desktop/**",
    "apps/browser_extension/**",
    "apps/browser_extension_tests/**",
]
SOURCE_SUFFIXES = (".cpp", ".hpp", ".h", ".cc", ".c", ".cmake", ".in", "CMakeLists.txt")


def xml_files(paths: list[str]) -> set[str]:
    out: set[str] = set()
    for path in paths:
        for cls in ET.parse(path).getroot().iter("class"):
            name = cls.get("filename", "").replace("\\", "/")
            if name:
                out.add(name)
    return out


def unmeasured_files(root: Path, measured: set[str]) -> list[str]:
    tracked = subprocess.check_output(["git", "ls-files"], cwd=root, text=True).splitlines()
    return sorted(
        f for f in tracked
        if f.endswith(SOURCE_SUFFIXES)
        and f not in measured
        and not any(pattern in f for pattern in (
            "/tests/", "third_party/", "examples/", "docs/",
            "apps/desktop/", "apps/browser_extension", "build/",
        ))
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xml-core", required=True)
    parser.add_argument("--xml-other", required=True)
    parser.add_argument("--write", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    measured = xml_files([args.xml_core, args.xml_other])
    missing = unmeasured_files(root, measured)
    config = root / "codecov.yml"
    text = config.read_text(encoding="utf-8")
    start = text.index("  ignore:\n") + len("  ignore:\n")
    end = text.index("\n# Flags are scoped", start)
    body = "".join(f'    - "{p}"\n' for p in BASE_IGNORE)
    body += "    # Files outside the Linux coverage build's instrumented scope\n"
    body += "".join(f'    - "{p}"\n' for p in missing)
    updated = text[:start] + body + text[end:]
    if args.write:
        config.write_text(updated, encoding="utf-8")
    print(f"measured={len(measured)} unmeasured={len(missing)} write={args.write}")
    return 0 if args.write else (1 if text != updated else 0)


if __name__ == "__main__":
    sys.exit(main())
