#!/usr/bin/env python3
"""按平台/架构/模块调试标识收集私有符号归档。

CI 在打包前调用：扫描构建目录中的 PDB / dSYM / ELF debug 文件，
生成 symbol-manifest.json 并复制到独立输出目录。GitHub Actions artifact
只对仓库成员可见，作为私有符号归档；错误提交/架构的 manifest 不匹配。
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import time


PDB_MAGIC = b"Microsoft C/C++ MSF 7.00\r\n\x1aDS\0\0\0"


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def u32(data: bytes, offset: int) -> int:
    return struct.unpack_from("<I", data, offset)[0]


def pdb_debug_id(path: Path) -> str:
    """读取 MSF 7.0 PDB stream #1 的 GUID + age；失败回退文件 SHA-256。"""
    try:
        data = path.read_bytes()
        if not data.startswith(PDB_MAGIC) or len(data) < 56:
            raise ValueError("not an MSF 7.0 PDB")
        block_size = u32(data, 32)
        dir_bytes = u32(data, 44)
        block_map = u32(data, 52)
        if block_size == 0 or dir_bytes == 0:
            raise ValueError("invalid PDB header")
        map_count = (dir_bytes + block_size - 1) // block_size
        block_numbers = [
            u32(data, block_map * block_size + i * 4) for i in range(map_count)
        ]
        directory = b"".join(
            data[block * block_size:(block + 1) * block_size]
            for block in block_numbers
        )[:dir_bytes]
        stream_count = u32(directory, 0)
        if stream_count < 2:
            raise ValueError("missing PDB stream #1")
        sizes = [u32(directory, 4 + i * 4) for i in range(stream_count)]
        cursor = 4 + stream_count * 4
        for stream_index, size in enumerate(sizes):
            if size == 0xFFFFFFFF:
                continue
            count = (size + block_size - 1) // block_size
            if stream_index != 1:
                cursor += count * 4
                continue
            blocks = [u32(directory, cursor + i * 4) for i in range(count)]
            stream = b"".join(
                data[block * block_size:(block + 1) * block_size]
                for block in blocks
            )[:size]
            if len(stream) < 28:
                raise ValueError("short PDB stream #1")
            age = u32(stream, 8)
            guid = stream[12:28]
            first = struct.unpack_from("<I", guid, 0)[0]
            second = struct.unpack_from("<H", guid, 4)[0]
            third = struct.unpack_from("<H", guid, 6)[0]
            rest = guid[8:].hex().upper()
            text = f"{first:08X}-{second:04X}-{third:04X}-{rest[:4]}-{rest[4:]}"
            return f"{text}-{age:X}"
        raise ValueError("PDB stream #1 not found")
    except Exception:
        return "sha256:" + sha256(path)


def elf_build_id(path: Path) -> str:
    try:
        result = subprocess.run(
            ["readelf", "-n", str(path)], capture_output=True, text=True,
            timeout=10, check=False,
        )
        marker = "Build ID:"
        for line in result.stdout.splitlines():
            if marker in line:
                return line.split(marker, 1)[1].strip()
    except Exception:
        pass
    return "sha256:" + sha256(path)


def dsym_uuid(path: Path) -> str:
    try:
        result = subprocess.run(
            ["dwarfdump", "--uuid", str(path)], capture_output=True, text=True,
            timeout=10, check=False,
        )
        for line in result.stdout.splitlines():
            if "UUID:" in line:
                return line.split("UUID:", 1)[1].strip()
    except Exception:
        pass
    return "sha256:" + sha256(path)


def walk_candidates(root: Path, suffix: str):
    for current, dirs, files in os.walk(root):
        dirs[:] = [d for d in dirs if d not in {
            "vcpkg_installed", "CMakeFiles", "Testing", ".git",
        }]
        for name in files:
            if name.endswith(suffix):
                yield Path(current) / name


def copy_retried(source: Path, target: Path, attempts: int = 14,
                delay: float = 2.0) -> None:
    """Copy a file that a sibling build process may still hold open.

    On Windows MSBuild/mspdbsrv and Defender can keep .pdb handles for tens
    of seconds after the build step exits, so the first CopyFile2 fails with
    WinError 32. A fixed 10x2s retry (~20s) was observed to be too short on
    loaded runners; use capped exponential backoff (~3 minutes total) so the
    symbol archive stays complete instead of failing the whole job.
    """
    last_error: Exception | None = None
    wait = delay
    for attempt in range(attempts):
        try:
            shutil.copy2(source, target)
            return
        except PermissionError as error:
            last_error = error
            time.sleep(wait)
            wait = min(wait * 1.5, 30.0)
    raise RuntimeError(
        f"cannot copy {source}: still locked by another process "
        f"({last_error})"
    ) from last_error


def collect_windows(root: Path, out: Path, platform: str, arch: str, commit: str):
    entries = []
    for source in walk_candidates(root, ".pdb"):
        module = source.stem
        target_dir = out / "pdb"
        target_dir.mkdir(parents=True, exist_ok=True)
        target = target_dir / source.name
        copy_retried(source, target)
        entries.append({
            "module": module,
            "platform": platform,
            "arch": arch,
            "commit": commit,
            "debug_id": pdb_debug_id(source),
            "file_sha256": sha256(source),
            "artifact": str(target.relative_to(out)).replace("\\", "/"),
        })
    return entries


def collect_macos(root: Path, out: Path, platform: str, arch: str, commit: str):
    entries = []
    for current, dirs, _files in os.walk(root):
        dirs[:] = [d for d in dirs if d not in {
            "vcpkg_installed", "CMakeFiles", "Testing", ".git",
        }]
        for name in list(dirs):
            if not name.endswith(".dSYM"):
                continue
            source = Path(current) / name
            dirs.remove(name)
            module = name[:-5]
            target_dir = out / "dsym"
            target_dir.mkdir(parents=True, exist_ok=True)
            target = target_dir / name
            if target.exists():
                shutil.rmtree(target)
            shutil.copytree(source, target)
            entries.append({
                "module": module,
                "platform": platform,
                "arch": arch,
                "commit": commit,
                "debug_id": dsym_uuid(source),
                "file_sha256": sha256(source / "Contents" / "Info.plist")
                               if (source / "Contents" / "Info.plist").exists()
                               else "",
                "artifact": str(target.relative_to(out)).replace("\\", "/"),
            })
    return entries


def collect_linux(root: Path, out: Path, platform: str, arch: str, commit: str):
    entries = []
    candidates = []
    for directory in ("bin", "lib"):
        base = root / directory
        if not base.exists():
            continue
        for source in base.rglob("*"):
            if not source.is_file():
                continue
            if source.suffix == ".so" or ".so." in source.name or (
                os.access(source, os.X_OK) and source.suffix == ""
            ):
                candidates.append(source)
    for source in candidates:
        module = source.name
        target_dir = out / "elf" / module
        target_dir.mkdir(parents=True, exist_ok=True)
        target = target_dir / (module + ".debug")
        command = ["objcopy", "--only-keep-debug", str(source), str(target)]
        try:
            subprocess.run(command, check=True, capture_output=True, timeout=30)
        except Exception:
            shutil.copy2(source, target)
        entries.append({
            "module": module,
            "platform": platform,
            "arch": arch,
            "commit": commit,
            "debug_id": elf_build_id(source),
            "file_sha256": sha256(source),
            "artifact": str(target.relative_to(out)).replace("\\", "/"),
        })
    return entries


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", required=True)
    parser.add_argument("--output-dir", required=True)
    parser.add_argument("--platform", required=True)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--commit", required=True)
    args = parser.parse_args()

    root = Path(args.build_dir).resolve()
    out = Path(args.output_dir).resolve()
    if not root.is_dir():
        raise SystemExit(f"build directory not found: {root}")
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)

    platform = args.platform.lower()
    if platform == "windows":
        entries = collect_windows(root, out, platform, args.arch, args.commit)
    elif platform == "macos":
        entries = collect_macos(root, out, platform, args.arch, args.commit)
    else:
        entries = collect_linux(root, out, platform, args.arch, args.commit)

    modules = {entry["module"] for entry in entries}
    missing = {"falcon-desktop", "falcon-daemon"} - modules
    if missing:
        raise SystemExit(
            "required symbol modules missing: " + ", ".join(sorted(missing)))

    manifest = {
        "platform": platform,
        "arch": args.arch,
        "commit": args.commit,
        "modules": sorted(entries, key=lambda item: item["module"]),
    }
    (out / "symbol-manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    print(f"collected {len(entries)} symbol modules for {platform}/{args.arch} "
          f"at {args.commit} into {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
