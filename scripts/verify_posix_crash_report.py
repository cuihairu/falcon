#!/usr/bin/env python3
"""DIAG-005: generate a real POSIX crash report and symbolize it offline."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from symbolize_crash_report import symbolize


def verify(probe: Path, architecture: str, commit: str) -> int:
    if not probe.exists():
        raise RuntimeError(f"crash probe not found: {probe}")
    if not shutil.which("llvm-symbolizer") and not shutil.which("addr2line"):
        raise RuntimeError("no llvm-symbolizer or addr2line available for symbolization")

    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        completed = subprocess.run(
            [str(probe), "--dir", str(root), "--process", "falcon-diag005-symbol"],
            capture_output=True, text=True, timeout=30, check=False,
        )
        # The POSIX reporter deliberately exits via _exit(128 + signal), so a
        # successful crash is a non-zero positive status. A zero status means
        # the probe did not crash and the report cannot be trusted.
        if completed.returncode == 0:
            raise RuntimeError("crash probe exited normally without crashing")

        reports = list(root.glob("*.json"))
        if len(reports) != 1:
            raise RuntimeError(f"expected one crash report, got {len(reports)}")
        report_path = reports[0]
        report = json.loads(report_path.read_text(encoding="utf-8"))
        if report.get("schema") != "falcon-posix-crash/1":
            raise RuntimeError("unexpected crash report schema")
        if report.get("process") != "falcon-diag005-symbol":
            raise RuntimeError("crash report process name mismatch")
        if report.get("signal_name") != "SIGABRT":
            raise RuntimeError("crash report signal mismatch")
        if not report.get("frames"):
            raise RuntimeError("crash report has no stack frames")

        output = root / "symbolized.json"
        result = symbolize(report_path, probe, None, None,
                           probe.name, architecture, commit, output)
        if not result["frames"]:
            raise RuntimeError("symbolizer produced no frames")
        if not any(frame.get("function") or frame.get("file")
                   for frame in result["frames"]):
            raise RuntimeError("symbolizer could not resolve any frame")

        print(json.dumps({
            "report": report,
            "symbolized_frames": result["frames"][:8],
            "debug_id": result["debug_id"],
        }, indent=2, ensure_ascii=False))
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--arch", default="x64")
    parser.add_argument("--commit", default="unknown")
    args = parser.parse_args()
    return verify(args.probe, args.arch, args.commit)


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as error:
        print(f"verify_posix_crash_report: {error}", file=sys.stderr)
        raise SystemExit(1)
