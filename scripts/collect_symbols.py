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
import tempfile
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
    if path.is_dir():
        dwarf = path / "Contents" / "Resources" / "DWARF" / path.name[:-5]
        if dwarf.is_file():
            return "sha256:" + sha256(dwarf)
        return ""
    return "sha256:" + sha256(path)


def walk_candidates(root: Path, suffix: str, exclude: set[Path] | None = None):
    excluded = {path.resolve() for path in (exclude or set())}
    for current, dirs, files in os.walk(root):
        current_path = Path(current).resolve()
        dirs[:] = [
            d for d in dirs
            if d not in {"vcpkg_installed", "CMakeFiles", "Testing", ".git"}
            and (current_path / d).resolve() not in excluded
        ]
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
    if source.resolve() == target.resolve():
        raise ValueError(f"cannot copy a file onto itself: {source}")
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
    # The archive output lives inside build-desktop. Exclude it so os.walk
    # never re-discovers files copied earlier in the same pass and tries to
    # copy them onto themselves (WinError 32 on Windows).
    for source in walk_candidates(root, ".pdb", exclude={out}):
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


REQUIRED_MODULES = ("falcon-desktop", "falcon-daemon")


def macos_module_name(dsym_name: str) -> str:
    """Map a .dSYM directory name to its module name.

    CMake may name a bundle target's dSYM `falcon-desktop.app.dSYM`; strip
    both the .dSYM suffix and the bundle extension so the module stays
    `falcon-desktop`.
    """
    module = dsym_name[:-5] if dsym_name.endswith(".dSYM") else dsym_name
    if module.endswith(".app"):
        module = module[:-4]
    return module


def macos_binaries(root: Path, module: str) -> list[Path]:
    """Find the built executable for a module (plain binary or .app bundle)."""
    bin_dir = root / "bin"
    found: list[Path] = []
    direct = bin_dir / module
    if direct.is_file():
        found.append(direct)
    if bin_dir.is_dir():
        for bundle in sorted(bin_dir.glob("*.app")):
            exe_dir = bundle / "Contents" / "MacOS"
            if not exe_dir.is_dir():
                continue
            for exe in sorted(exe_dir.iterdir()):
                if exe.is_file() and exe.name == module:
                    found.append(exe)
    return found


def collect_macos(root: Path, out: Path, platform: str, arch: str, commit: str):
    entries = []
    found_modules: set[str] = set()
    excluded = {out.resolve()}
    for current, dirs, _files in os.walk(root):
        current_path = Path(current).resolve()
        dirs[:] = [
            d for d in dirs
            if d not in {"vcpkg_installed", "CMakeFiles", "Testing", ".git"}
            and (current_path / d).resolve() not in excluded
        ]
        for name in list(dirs):
            if not name.endswith(".dSYM"):
                continue
            source = Path(current) / name
            dirs.remove(name)
            module = macos_module_name(name)
            target_dir = out / "dsym"
            target_dir.mkdir(parents=True, exist_ok=True)
            target = target_dir / name
            if target.exists():
                shutil.rmtree(target)
            shutil.copytree(source, target)
            found_modules.add(module)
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

    # A Release build without -g emits no dSYM and CMake's Unix Makefiles
    # generator does not run dsymutil. Fall back to running dsymutil on the
    # built binaries so the archive keeps the required modules.
    for module in REQUIRED_MODULES:
        if module in found_modules:
            continue
        binaries = macos_binaries(root, module)
        if not binaries:
            continue
        target_dir = out / "dsym"
        target_dir.mkdir(parents=True, exist_ok=True)
        target = target_dir / (module + ".dSYM")
        if target.exists():
            shutil.rmtree(target)
        try:
            result = subprocess.run(
                ["dsymutil", str(binaries[0]), "-o", str(target)],
                capture_output=True, text=True, timeout=600, check=False,
            )
        except (OSError, subprocess.SubprocessError) as error:
            print(
                f"dsymutil unavailable for {binaries[0]}: {error}",
                file=sys.stderr,
            )
            continue
        if result.returncode != 0 or not target.exists():
            print(
                f"dsymutil failed for {binaries[0]}: {result.stderr.strip()}",
                file=sys.stderr,
            )
            continue
        entries.append({
            "module": module,
            "platform": platform,
            "arch": arch,
            "commit": commit,
            "debug_id": dsym_uuid(target),
            "file_sha256": sha256(target / "Contents" / "Info.plist")
                           if (target / "Contents" / "Info.plist").exists()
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


def self_test() -> int:
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        out = root / "symbols"
        pdb_dir = out / "pdb"
        pdb_dir.mkdir(parents=True)
        bin_dir = root / "bin"
        bin_dir.mkdir()
        source = bin_dir / "falcon-desktop.pdb"
        source.write_bytes(b"desktop")
        (bin_dir / "falcon-daemon.pdb").write_bytes(b"daemon")
        archived = pdb_dir / "falcon-desktop.pdb"
        archived.write_bytes(b"desktop")

        # The unfiltered walk must see the archived copy, reproducing the
        # Windows self-copy that failed with WinError 32 in CI.
        if len(list(walk_candidates(root, ".pdb"))) != 3:
            print("collect_symbols self-test: fixture did not reproduce archive walk",
                  file=sys.stderr)
            return 1
        filtered = sorted(p.name for p in walk_candidates(root, ".pdb",
                                                          exclude={out}))
        if filtered != ["falcon-daemon.pdb", "falcon-desktop.pdb"]:
            print(f"collect_symbols self-test: exclusion failed ({filtered})",
                  file=sys.stderr)
            return 1

        try:
            copy_retried(archived, archived)
        except ValueError:
            pass
        else:
            print("collect_symbols self-test: self-copy was not rejected",
                  file=sys.stderr)
            return 1

        target = pdb_dir / "copy.pdb"
        copy_retried(source, target, attempts=1, delay=0)
        if target.read_bytes() != b"desktop":
            print("collect_symbols self-test: normal copy failed", file=sys.stderr)
            return 1
        if macos_module_name("falcon-desktop.app.dSYM") != "falcon-desktop":
            print("collect_symbols self-test: bundle dSYM module name failed",
                  file=sys.stderr)
            return 1
        if macos_module_name("falcon-daemon.dSYM") != "falcon-daemon":
            print("collect_symbols self-test: plain dSYM module name failed",
                  file=sys.stderr)
            return 1
    print("collect_symbols self-test: allow 1/1, forbid 2/2")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--build-dir")
    parser.add_argument("--output-dir")
    parser.add_argument("--platform")
    parser.add_argument("--arch")
    parser.add_argument("--commit")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    for required in ("build_dir", "output_dir", "platform", "arch", "commit"):
        if not getattr(args, required):
            parser.error(f"--{required.replace('_', '-')} is required")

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
    missing = set(REQUIRED_MODULES) - modules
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
