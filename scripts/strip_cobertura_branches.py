#!/usr/bin/env python3
"""Strip branch/condition attributes from gcovr Cobertura XML for Codecov.

Codecov's Cobertura parser classifies every line with an incomplete
``condition-coverage`` attribute as *partial* and excludes it from the
covered-line numerator, while gcovr's ``--fail-under-line`` gate counts any
line with ``hits > 0`` as covered. The resulting Codecov line number (~46%)
does not match the gated line coverage (~89%). The CI gate is a line-coverage
policy, so the report uploaded to Codecov must describe line hits only.

Usage:
  python3 scripts/strip_cobertura_branches.py INPUT_XML OUTPUT_XML
"""
import argparse
import sys
import xml.etree.ElementTree as ET


def strip_branches(src: str, dst: str) -> tuple[int, int]:
    """Remove branch coverage metadata; return (line_count, stripped_lines)."""
    tree = ET.parse(src)
    root = tree.getroot()
    stripped = 0
    for line in root.iter("line"):
        if "branch" in line.attrib:
            del line.attrib["branch"]
            stripped += 1
        if "condition-coverage" in line.attrib:
            del line.attrib["condition-coverage"]
        for cond in list(line.findall("conditions")):
            line.remove(cond)
    root.set("branch-rate", "0.0")
    root.set("branches-covered", "0")
    root.set("branches-valid", "0")
    for element in root.iter():
        if element.tag in ("package", "class", "method"):
            element.set("branch-rate", "0.0")
    tree.write(dst, encoding="utf-8", xml_declaration=True)
    return stripped, stripped


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("src")
    parser.add_argument("dst")
    args = parser.parse_args(argv)
    count, _ = strip_branches(args.src, args.dst)
    print(f"Normalized {args.src} -> {args.dst} ({count} branch lines removed)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
