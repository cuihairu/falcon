#!/usr/bin/env python3
"""Summarize a Cobertura coverage.xml by directory and top missed files.

Usage:
  python3 scripts/analyze_coverage_xml.py <coverage.xml> [--top 30]
"""
import argparse
import sys
import xml.etree.ElementTree as ET
from collections import defaultdict


def summarize(path: str, top: int) -> int:
    root = ET.parse(path).getroot()
    by_dir = defaultdict(lambda: [0, 0])
    rows = []
    for cls in root.iter("class"):
        filename = cls.get("filename", "")
        lines = cls.find("lines")
        if lines is None:
            continue
        valid = sum(1 for line in lines if line.get("hits") != "0")
        total = len(lines)
        missed = total - valid
        key = "/".join(filename.split("/")[:3])
        by_dir[key][0] += valid
        by_dir[key][1] += total
        rows.append((missed, valid, total, filename))
    covered = sum(v[0] for v in by_dir.values())
    counted = sum(v[1] for v in by_dir.values())
    pct = 100.0 * covered / counted if counted else 0.0
    print(f"TOTAL {covered}/{counted} ({pct:.2f}%) missed={counted-covered}")
    for key, (valid, total) in sorted(by_dir.items()):
        print(f"  {100.0 * valid / total:6.2f}%  {valid:5d}/{total:5d}  {key}")
    print(f"Top {top} missed files:")
    for missed, valid, total, filename in sorted(rows, reverse=True)[:top]:
        print(f"  {missed:5d} missed  {valid:5d}/{total:5d}  {filename}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("xml")
    parser.add_argument("--top", type=int, default=30)
    args = parser.parse_args()
    return summarize(args.xml, args.top)


if __name__ == "__main__":
    sys.exit(main())
