#!/usr/bin/env python3
"""DIAG-005: offline symbolization for POSIX Falcon crash reports.

The POSIX reporter writes raw return addresses into a JSON report so the crash
path stays offline and allocation-light. This tool resolves those addresses
later with llvm-symbolizer or addr2line, and optionally verifies that the
binary/debug file matches the private symbol manifest by debug id.
"""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from collect_symbols import dsym_uuid, elf_build_id, sha256


def debug_id(path: Path) -> str:
    if path.name.endswith(".dSYM"):
        return dsym_uuid(path)
    return elf_build_id(path)


def platform_name() -> str:
    if sys.platform.startswith("linux"):
        return "linux"
    if sys.platform == "darwin":
        return "darwin"
    return "windows"


def manifest_entry(manifest: dict, module: str) -> dict:
    for entry in manifest.get("entries", []):
        if entry.get("module") == module:
            return entry
    raise RuntimeError(f"no manifest entry for module {module!r}")


def verify_manifest(manifest: dict, module: str, architecture: str,
                    commit: str, actual_debug_id: str) -> dict:
    entry = manifest_entry(manifest, module)
    expected = {
        "platform": platform_name(),
        "arch": architecture,
        "commit": commit,
        "debug_id": actual_debug_id,
    }
    for field, value in expected.items():
        if entry.get(field) != value:
            raise RuntimeError(
                f"manifest {field} mismatch for {module!r}: "
                f"expected {value!r}, got {entry.get(field)!r}"
            )
    return entry


def frame_addresses(report: dict) -> list[str]:
    frames = []
    for frame in report.get("frames", []):
        if isinstance(frame, dict):
            address = frame.get("address", "")
        else:
            address = str(frame)
        if not address:
            continue
        if not address.lower().startswith("0x"):
            address = "0x" + address
        frames.append(address)
    return frames


def resolve_addresses(object_path: Path, addresses: list[str]) -> list[dict]:
    symbolizer = shutil.which("llvm-symbolizer")
    if symbolizer:
        command = [symbolizer, f"--obj={object_path}", "--functions=linkage",
                   "--inlines", "--output-style=JSON"]
        completed = subprocess.run(
            [*command, *addresses], capture_output=True, text=True, timeout=60,
            check=False,
        )
        if completed.returncode == 0 and completed.stdout.strip():
            parsed = parse_llvm_json(completed.stdout, addresses)
            if parsed and any(item["function"] or item["file"] for item in parsed):
                return parsed
        # Older llvm-symbolizer builds do not support --output-style=JSON;
        # fall back to addr2line instead of accepting empty results.
        symbolizer = None

    addr2line = shutil.which("addr2line")
    if not addr2line:
        raise RuntimeError("neither llvm-symbolizer nor addr2line is available")
    resolved = []
    for address in addresses:
        completed = subprocess.run(
            [addr2line, "-f", "-C", "-e", str(object_path), address],
            capture_output=True, text=True, timeout=30, check=False,
        )
        lines = completed.stdout.splitlines() if completed.returncode == 0 else []
        function = lines[0] if lines else ""
        location = lines[1] if len(lines) > 1 else ""
        file_name, _, line = location.rpartition(":")
        resolved.append({
            "address": address,
            "function": function or "",
            "file": file_name or "",
            "line": int(line) if line.isdigit() else 0,
        })
    return resolved


def parse_llvm_json(text: str, addresses: list[str]) -> list[dict]:
    try:
        payload = json.loads(text)
    except json.JSONDecodeError:
        return []
    resolved = []
    for index, address in enumerate(addresses):
        entry = payload[index] if index < len(payload) else {}
        symbols = entry.get("Symbol", []) if isinstance(entry, dict) else []
        first = symbols[0] if symbols else {}
        resolved.append({
            "address": address,
            "function": first.get("FunctionName", ""),
            "file": first.get("FileName", ""),
            "line": int(first.get("Line", 0) or 0),
        })
    return resolved


def symbolize(report_path: Path, binary: Path, debug_file: Path | None,
              manifest_path: Path | None, module: str, architecture: str,
              commit: str, output: Path | None) -> dict:
    report = json.loads(report_path.read_text(encoding="utf-8"))
    if report.get("schema") != "falcon-posix-crash/1":
        raise RuntimeError("unsupported crash report schema")

    object_path = debug_file or binary
    actual_id = debug_id(object_path)
    manifest_match = None
    if manifest_path:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        manifest_match = verify_manifest(manifest, module, architecture,
                                         commit, actual_id)

    addresses = frame_addresses(report)
    frames = resolve_addresses(object_path, addresses) if addresses else []
    result = {
        "report": str(report_path),
        "binary": str(binary),
        "debug_object": str(object_path),
        "debug_id": actual_id,
        "platform": report.get("platform", ""),
        "process": report.get("process", ""),
        "pid": report.get("pid", 0),
        "signal": report.get("signal_name", ""),
        "manifest_match": manifest_match,
        "frames": frames,
    }
    if output:
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n",
                          encoding="utf-8")
    return result


def self_test() -> int:
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        binary = root / "falcon-probe"
        binary.write_bytes(b"DIAG-005 fake binary")
        actual_id = "sha256:" + sha256(binary)
        manifest = {
            "entries": [{
                "module": "falcon-probe",
                "platform": platform_name(),
                "arch": "x64",
                "commit": "abc123",
                "debug_id": actual_id,
                "artifact": "elf/falcon-probe/falcon-probe.debug",
            }],
        }
        manifest_path = root / "symbol-manifest.json"
        manifest_path.write_text(json.dumps(manifest), encoding="utf-8")

        if verify_manifest(manifest, "falcon-probe", "x64", "abc123", actual_id) is None:
            raise AssertionError("matching manifest rejected")
        for bad in (
            lambda entry: entry.update(commit="wrong"),
            lambda entry: entry.update(debug_id="sha256:wrong"),
            lambda entry: entry.update(arch="arm64"),
        ):
            broken = json.loads(json.dumps(manifest))
            bad(broken["entries"][0])
            try:
                verify_manifest(broken, "falcon-probe", "x64", "abc123", actual_id)
            except RuntimeError:
                pass
            else:
                raise AssertionError("mismatched manifest accepted")

        report = {
            "schema": "falcon-posix-crash/1",
            "platform": platform_name(),
            "process": "falcon-probe",
            "pid": 7,
            "signal": 6,
            "signal_name": "SIGABRT",
            "frames": ["0x10", "0x20"],
        }
        report_path = root / "crash.json"
        report_path.write_text(json.dumps(report), encoding="utf-8")
        assert frame_addresses(report) == ["0x10", "0x20"]
        parsed = parse_llvm_json(
            json.dumps([
                {"Symbol": [{"FunctionName": "first", "FileName": "a.cpp", "Line": 1}]},
                {"Symbol": [{"FunctionName": "second", "FileName": "b.cpp", "Line": 2}]},
            ]), ["0x10", "0x20"])
        assert [item["function"] for item in parsed] == ["first", "second"]
    print("symbolize_crash_report self-test: OK")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--report", type=Path)
    parser.add_argument("--binary", type=Path)
    parser.add_argument("--debug-file", type=Path)
    parser.add_argument("--manifest", type=Path)
    parser.add_argument("--module", default="")
    parser.add_argument("--arch", default="x64")
    parser.add_argument("--commit", default="unknown")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()

    if args.self_test:
        return self_test()
    if not args.report or not args.binary:
        parser.error("--report and --binary are required unless --self-test is used")
    module = args.module or args.binary.name
    result = symbolize(args.report, args.binary, args.debug_file, args.manifest,
                       module, args.arch, args.commit, args.output)
    print(json.dumps(result, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as error:
        print(f"symbolize_crash_report: {error}", file=sys.stderr)
        raise SystemExit(1)
