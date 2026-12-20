#!/usr/bin/env python3
"""DIAG-002 符号归档最终验收。

从真实 PDB 中选取一个有行号信息的函数，生成测试转储元数据 JSON；
校验 manifest 的平台/架构/提交/调试标识与实际 PDB 一致，并用 PDB 行表
还原函数名与源码行。错误提交或错误调试标识必须被拒绝。
"""

import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys

from collect_symbols import pdb_debug_id


GPROC = re.compile(r"S_GPROC32[^`]*`([^`]+)`")
ADDR = re.compile(r"addr = 0001:(\d+)")
LINE_RANGE = re.compile(r"0001:([0-9A-Fa-f]+)-([0-9A-Fa-f]+),")
LINE_ENTRY = re.compile(r"(\d+)\s+([0-9A-Fa-f]+)")


def run_pdbutil(pdbutil: str, *flags: str, pdb: Path) -> str:
    completed = subprocess.run(
        [pdbutil, "dump", *flags, str(pdb)],
        capture_output=True, text=True, timeout=120, check=False,
    )
    if completed.returncode != 0:
        raise RuntimeError(completed.stderr.strip() or "llvm-pdbutil failed")
    return completed.stdout


def first_symbol(pdbutil: str, pdb: Path, wanted: str) -> dict:
    text = run_pdbutil(pdbutil, "--symbols", pdb=pdb)
    name = ""
    for line in text.splitlines():
        if "S_GPROC32" not in line:
            continue
        match = GPROC.search(line)
        if match:
            name = match.group(1).strip()
        if wanted and wanted not in name:
            name = ""
            continue
        # Address is on one of the following detail lines.
        index = text.index(line) + len(line)
        detail = text[index:index + 400]
        addr = ADDR.search(detail)
        if addr:
            return {"name": name, "offset": int(addr.group(1))}
    raise RuntimeError(f"no S_GPROC32 symbol found for {wanted!r}")


def source_line(pdbutil: str, pdb: Path, offset: int) -> tuple[str, int]:
    text = run_pdbutil(pdbutil, "-l", pdb=pdb)
    lines = text.splitlines()
    current_file = ""
    for index, line in enumerate(lines):
        stripped = line.strip()
        if (stripped and not line.startswith(" ") and "(" in stripped
                and "SHA-256" in stripped):
            current_file = stripped.split("(SHA-256", 1)[0].strip()
            continue
        range_match = LINE_RANGE.search(line)
        if not range_match or not current_file:
            continue
        start = int(range_match.group(1), 16)
        end = int(range_match.group(2), 16)
        if not start <= offset <= end:
            continue
        entries = []
        for following in lines[index + 1:index + 5]:
            if LINE_RANGE.search(following) or (
                    following.strip() and not following.startswith(" ")):
                break
            entries.append(following)
        best_line = 0
        best_addr = -1
        for entry in LINE_ENTRY.finditer(" ".join(entries)):
            number = int(entry.group(1))
            address = int(entry.group(2), 16)
            if address <= offset and address >= best_addr:
                best_line, best_addr = number, address
        if best_line:
            return current_file, best_line
    raise RuntimeError(f"no source line found for offset {offset:#x}")


def manifest_entry(manifest: dict, module: str) -> dict:
    for entry in manifest.get("modules", []):
        if entry.get("module") == module:
            return entry
    raise RuntimeError(f"module {module!r} missing from manifest")


def matches(entry: dict, platform: str, arch: str, commit: str, debug_id: str) -> bool:
    return (entry.get("platform") == platform
            and entry.get("arch") == arch
            and entry.get("commit") == commit
            and entry.get("debug_id") == debug_id)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--pdb", type=Path, required=True)
    parser.add_argument("--module", required=True)
    parser.add_argument("--symbol", default="")
    parser.add_argument("--platform", required=True)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--commit", required=True)
    parser.add_argument("--dump-json", type=Path, required=True)
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--pdbutil", default=shutil.which("llvm-pdbutil") or "")
    args = parser.parse_args()

    if not args.pdbutil:
        raise SystemExit("llvm-pdbutil not found")
    if not args.pdb.is_file():
        raise SystemExit(f"PDB not found: {args.pdb}")

    manifest = json.loads(args.manifest.read_text(encoding="utf-8"))
    entry = manifest_entry(manifest, args.module)
    actual_debug_id = pdb_debug_id(args.pdb)
    if not matches(entry, args.platform, args.arch, args.commit, actual_debug_id):
        raise SystemExit(
            "symbol manifest does not match PDB: "
            f"manifest={entry.get('debug_id')}@{entry.get('commit')} "
            f"actual={actual_debug_id}@{args.commit}")

    symbol = first_symbol(args.pdbutil, args.pdb, args.symbol)
    file_name, line_number = source_line(args.pdbutil, args.pdb, symbol["offset"])
    dump = {
        "module": args.module,
        "platform": args.platform,
        "arch": args.arch,
        "commit": args.commit,
        "debug_id": actual_debug_id,
        "frames": [{
            "function": symbol["name"],
            "file": file_name,
            "line": line_number,
            "offset": f"0x{symbol['offset']:x}",
        }],
    }
    args.dump_json.parent.mkdir(parents=True, exist_ok=True)
    args.dump_json.write_text(
        json.dumps(dump, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    wrong_commit = dict(entry)
    wrong_commit["commit"] = "0" * 40
    wrong_debug = dict(entry)
    wrong_debug["debug_id"] = "00000000-0000-0000-0000-000000000000-1"
    if matches(wrong_commit, args.platform, args.arch, args.commit, actual_debug_id):
        raise SystemExit("wrong commit was incorrectly accepted")
    if matches(wrong_debug, args.platform, args.arch, args.commit, actual_debug_id):
        raise SystemExit("wrong debug id was incorrectly accepted")

    frame = dump["frames"][0]
    report = f"""# DIAG-002 符号归档验收

- 模块：`{args.module}`
- 平台/架构/提交：`{args.platform}` / `{args.arch}` / `{args.commit}`
- 调试标识：`{actual_debug_id}`
- 测试转储：{args.dump_json.as_posix()}
- 还原函数：`{frame['function']}`
- 还原源码行：`{frame['file']}:{frame['line']}`
- 错误提交：拒绝
- 错误调试标识：拒绝

结论：CI 私有归档的 manifest 与真实 PDB 调试标识一致，测试转储可还原函数与源码行；错误版本的符号不匹配。
"""
    args.report.parent.mkdir(parents=True, exist_ok=True)
    args.report.write_text(report, encoding="utf-8")
    print(f"DIAG-002: symbol archive verification passed ({args.module})")
    print(f"Dump: {args.dump_json}")
    print(f"Report: {args.report}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
