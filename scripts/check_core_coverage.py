#!/usr/bin/env python3
"""Collect and guard line coverage of libs/core with clang-cl + llvm-cov.

Typical usage on Windows (clang-cl, Ninja, VS CodeCoverage/LLVM toolchain):

    python scripts/check_core_coverage.py --collect \
        --source-dir . \
        --build-dir C:/Users/cui/AppData/Local/Temp/falcon-cov \
        --threshold 98.0

The script configures the build for LLVM source-based coverage, runs the full
CTest suite under LLVM_PROFILE_FILE, merges all profraw files, exports a
coverage JSON report, and fails when core line coverage drops below the
threshold. It also supports --report-only against an existing build directory
and --self-test for the parsing/guard logic (registered as a CTest guard).
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

CORE_MARKER = "libs/core"
TEST_MARKER = "\\tests\\"
PROFILE_RUNTIME = "C:/Users/cui/scoop/apps/llvm/current/lib/clang/23/lib/windows/clang_rt.profile-x86_64.lib"


def _is_core_source(filename: str) -> bool:
    """Return True for production libs/core sources (excluding tests)."""
    normalized = filename.replace("/", "\\")
    if CORE_MARKER.replace("/", "\\") not in normalized:
        return False
    if TEST_MARKER in normalized or "\\test\\" in normalized:
        return False
    return True


def core_line_stats(export_data: dict) -> dict:
    """Compute line-coverage totals and per-file rows for libs/core only."""
    covered = 0
    counted = 0
    rows = []
    for entry in export_data.get("data", []):
        for file_info in entry.get("files", []):
            filename = file_info.get("filename", "")
            if not _is_core_source(filename):
                continue
            lines = file_info.get("summary", {}).get("lines", {})
            file_covered = int(lines.get("covered", 0))
            file_counted = int(lines.get("count", 0))
            covered += file_covered
            counted += file_counted
            rows.append({
                "filename": filename,
                "covered": file_covered,
                "counted": file_counted,
                "percent": (100.0 * file_covered / file_counted) if file_counted else 100.0,
            })
    percent = (100.0 * covered / counted) if counted else 0.0
    rows.sort(key=lambda row: (row["counted"] - row["covered"], row["filename"]), reverse=True)
    return {
        "covered": covered,
        "counted": counted,
        "missed": counted - covered,
        "percent": percent,
        "files": rows,
    }


def threshold_ok(percent: float, threshold: float) -> bool:
    """Coverage passes when it is greater than or equal to the threshold."""
    return counted_percent_valid(percent) and percent >= threshold


def counted_percent_valid(percent: float) -> bool:
    """Reject NaN or out-of-range percentages."""
    return percent == percent and 0.0 <= percent <= 100.0


def format_report(stats: dict, threshold: float) -> str:
    """Render a concise report with the lowest-covered files first."""
    status = "PASS" if threshold_ok(stats["percent"], threshold) else "FAIL"
    out = [
        f"libs/core line coverage: {stats['covered']}/{stats['counted']} "
        f"({stats['percent']:.2f}%) threshold={threshold:.2f}% [{status}]",
        "Lowest-covered files:",
    ]
    for row in stats["files"][:15]:
        out.append(
            f"  {row['covered']:5d}/{row['counted']:5d} "
            f"({row['percent']:6.2f}%)  {row['filename']}"
        )
    return "\n".join(out)


def patch_plugin_export_defs(build_dir: Path) -> int:
    """Exclude LLVM instrumentation counters from CMake WINDOWS_EXPORT_ALL_SYMBOLS defs.

    CMake's __create_def exports every global symbol from instrumented objects,
    including __profc_* counters, which lld-link rejects as DLL exports. Filter
    those counters from the generated PRE_LINK steps in the temporary build dir.
    """
    build_ninja = build_dir / "build.ninja"
    if not build_ninja.exists():
        return 0
    helper = build_dir / "filter_export_def.py"
    helper.write_text(
        "import sys\n"
        "from pathlib import Path\n"
        "p = Path(sys.argv[1])\n"
        "lines = p.read_text(encoding='utf-8', errors='replace').splitlines(True)\n"
        "kept = [l for l in lines if '__profc_' not in l and '__profd_' not in l "
        "and '__llvm_profile' not in l]\n"
        "p.write_text(''.join(kept), encoding='utf-8')\n",
        encoding="utf-8",
    )
    lines = build_ninja.read_text(encoding="utf-8").splitlines(True)
    patched = 0
    for index, line in enumerate(lines):
        if line.startswith("  PRE_LINK = ") and " --nm=" in line and "exports.def" in line:
            def_file = line.split(" --nm=")[0].split("__create_def ")[1].strip()
            lines[index] = line.rstrip("\r\n") + f' && python "{helper}" {def_file}\n'
            patched += 1
    if patched:
        build_ninja.write_text("".join(lines), encoding="utf-8")
    return patched


def merge_summary_exports(export_jsons: list[dict]) -> dict:
    """Merge per-object llvm-cov summary exports by filename.

    llvm-cov export only applies one object's coverage mapping when several
    objects are passed in a single invocation, so export each executable
    separately and combine the per-file line totals with a max across objects.
    """
    merged: dict[str, dict[str, int]] = {}
    for export_data in export_jsons:
        for entry in export_data.get("data", []):
            for file_info in entry.get("files", []):
                filename = file_info.get("filename", "")
                lines = file_info.get("summary", {}).get("lines", {})
                covered = int(lines.get("covered", 0))
                count = int(lines.get("count", 0))
                row = merged.setdefault(filename, {"covered": 0, "count": 0})
                row["covered"] = max(row["covered"], covered)
                row["count"] = max(row["count"], count)
    return {
        "data": [{
            "files": [
                {"filename": name, "summary": {"lines": totals}}
                for name, totals in sorted(merged.items())
            ]
        }]
    }


def export_coverage_summary(build_dir: Path, profdata: Path) -> dict:
    """Export and merge line summaries for every instrumented test executable."""
    exes = sorted((build_dir / "bin").glob("*.exe"))
    if not exes:
        raise RuntimeError(f"no instrumented executables found in {build_dir / 'bin'}")
    exports: list[dict] = []
    for exe in exes:
        cmd = [
            "llvm-cov", "export", "--format=text", "--summary-only", str(exe),
            f"--instr-profile={profdata}",
            "--ignore-filename-regex=vcpkg|tests|Qt",
        ]
        result = subprocess.run(cmd, cwd=build_dir, capture_output=True, text=True, errors="replace")
        if result.returncode != 0:
            raise RuntimeError(f"llvm-cov export failed for {exe.name}: {result.stderr.strip()[:300]}")
        exports.append(json.loads(result.stdout))
    return merge_summary_exports(exports)


def _run(cmd: list[str], *, cwd: Path | None = None, env: dict | None = None) -> None:
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, cwd=cwd, env=env, check=True)


def find_profile_runtime() -> str:
    """Locate the clang profile runtime library next to llvm-profdata."""
    profdata = shutil.which("llvm-profdata")
    if profdata:
        root = Path(profdata).resolve().parent.parent
        candidates = sorted(root.glob("lib/clang/*/lib/windows/clang_rt.profile-x86_64.lib"))
        if candidates:
            return str(candidates[-1])
    return PROFILE_RUNTIME


def build_coverage_commands(source_dir: Path, build_dir: Path) -> dict:
    """Construct the configure/build/test/merge/export command sequence."""
    runtime = find_profile_runtime()
    profile_dir = build_dir / "profiles-core"
    return {
        "configure": [
            "cmake", "-S", str(source_dir), "-B", str(build_dir),
            "-G", "Ninja",
            "-DCMAKE_C_COMPILER=clang-cl",
            "-DCMAKE_CXX_COMPILER=clang-cl",
            "-DCMAKE_BUILD_TYPE=Debug",
            "-DCMAKE_PREFIX_PATH=C:/Qt",
            "-DQt6_DIR=C:/Qt/lib/cmake/Qt6",
            "-DCMAKE_CXX_FLAGS=/EHsc -w -fprofile-instr-generate -fcoverage-mapping",
            "-DCMAKE_C_FLAGS=-w -fprofile-instr-generate -fcoverage-mapping",
            f"-DCMAKE_EXE_LINKER_FLAGS={runtime}",
            f"-DCMAKE_SHARED_LINKER_FLAGS={runtime}",
            f"-DCMAKE_MODULE_LINKER_FLAGS={runtime}",
            "-DFALCON_ENABLE_MEDIA=OFF",
            "-DFALCON_BUILD_TESTS=ON",
        ],
        "build": ["ninja", "-j", "8", "-k", "0"],
        "ctest": ["ctest", "--output-on-failure", "-j", "8"],
        "profile_dir": profile_dir,
        "profile_pattern": str(profile_dir / "p-%p-%m.profraw"),
        "profdata": profile_dir / "core.profdata",
        "export_json": build_dir / "core-coverage.json",
    }


def collect(source_dir: Path, build_dir: Path, threshold: float, *, report_only: bool = False) -> dict:
    """Run the coverage pipeline or reuse an existing build and report."""
    cmds = build_coverage_commands(source_dir.resolve(), build_dir.resolve())
    profile_dir = cmds["profile_dir"]
    profdata = cmds["profdata"]
    export_json = cmds["export_json"]
    env = os.environ.copy()
    env["PATH"] = str(build_dir / "bin") + os.pathsep + env.get("PATH", "")

    if not report_only:
        build_dir.mkdir(parents=True, exist_ok=True)
        profile_dir.mkdir(parents=True, exist_ok=True)
        _run(cmds["configure"], cwd=build_dir)
        patch_plugin_export_defs(build_dir)
        _run(cmds["build"], cwd=build_dir)

        for stale in profile_dir.glob("p-*.profraw"):
            stale.unlink()
        prof_env = env.copy()
        prof_env["LLVM_PROFILE_FILE"] = cmds["profile_pattern"]
        _run(cmds["ctest"], cwd=build_dir, env=prof_env)

        raw_files = sorted(profile_dir.glob("p-*.profraw"))
        if not raw_files:
            raise RuntimeError(f"no profraw files collected in {profile_dir}")
        response_file = profile_dir / "list.rsp"
        response_file.write_text(
            "\n".join(f'"{path}"' for path in raw_files) + "\n", encoding="utf-8"
        )
        _run(
            ["llvm-profdata", "merge", "-sparse", f"@{response_file}", "-o", str(profdata)],
            cwd=build_dir,
        )
        export_data = export_coverage_summary(build_dir, profdata)
        export_json.write_text(json.dumps(export_data), encoding="utf-8")
    else:
        export_data = json.loads(export_json.read_text(encoding="utf-8"))
    stats = core_line_stats(export_data)
    report = format_report(stats, threshold)
    print(report)
    (build_dir / "core-coverage-summary.txt").write_text(report + "\n", encoding="utf-8")
    if not threshold_ok(stats["percent"], threshold):
        raise SystemExit(1)
    return stats


def self_test() -> None:
    """Validate filtering, totals, formatting and threshold boundaries."""
    sample = {
        "data": [{
            "files": [
                {"filename": "C:\\repo\\libs\\core\\src\\a.cpp", "summary": {"lines": {"count": 100, "covered": 98}}},
                {"filename": "C:\\repo\\libs\\core\\src\\b.cpp", "summary": {"lines": {"count": 100, "covered": 97}}},
                {"filename": "C:\\repo\\libs\\core\\tests\\unit\\a_test.cpp", "summary": {"lines": {"count": 50, "covered": 0}}},
                {"filename": "C:\\repo\\libs\\scheduler\\src\\s.cpp", "summary": {"lines": {"count": 50, "covered": 0}}},
            ]
        }]
    }
    stats = core_line_stats(sample)
    assert stats["counted"] == 200, stats
    assert stats["covered"] == 195, stats
    assert abs(stats["percent"] - 97.5) < 1e-9, stats
    assert len(stats["files"]) == 2, stats
    assert threshold_ok(98.0, 98.0)
    assert not threshold_ok(97.99, 98.0)
    assert not threshold_ok(float("nan"), 98.0)
    assert "[PASS]" in format_report({"covered": 98, "counted": 100, "percent": 98.0, "files": []}, 98.0)
    assert "[FAIL]" in format_report({"covered": 97, "counted": 100, "percent": 97.0, "files": []}, 98.0)
    cmds = build_coverage_commands(Path("C:/repo"), Path("C:/build"))
    assert "-fprofile-instr-generate" in " ".join(cmds["configure"])
    assert "clang-cl" in " ".join(cmds["configure"])
    assert _is_core_source("C:\\repo\\libs\\core\\src\\a.cpp")
    assert not _is_core_source("C:\\repo\\libs\\core\\tests\\unit\\a_test.cpp")
    assert not _is_core_source("C:\\repo\\libs\\scheduler\\src\\s.cpp")
    merged = merge_summary_exports([
        {"data": [{"files": [
            {"filename": "C:\\repo\\libs\\core\\src\\a.cpp",
             "summary": {"lines": {"count": 100, "covered": 80}}},
            {"filename": "C:\\repo\\libs\\core\\src\\b.cpp",
             "summary": {"lines": {"count": 20, "covered": 20}}},
        ]}]},
        {"data": [{"files": [
            {"filename": "C:\\repo\\libs\\core\\src\\a.cpp",
             "summary": {"lines": {"count": 100, "covered": 90}}},
            {"filename": "C:\\repo\\libs\\core\\src\\c.cpp",
             "summary": {"lines": {"count": 30, "covered": 10}}},
        ]}]},
    ])
    by_name = {item["filename"]: item["summary"]["lines"]
               for item in merged["data"][0]["files"]}
    assert len(by_name) == 3, by_name
    assert by_name["C:\\repo\\libs\\core\\src\\a.cpp"] == {"covered": 90, "count": 100}
    assert by_name["C:\\repo\\libs\\core\\src\\b.cpp"] == {"covered": 20, "count": 20}
    assert by_name["C:\\repo\\libs\\core\\src\\c.cpp"] == {"covered": 10, "count": 30}
    assert abs(core_line_stats(merged)["percent"] - 120.0 / 150.0 * 100.0) < 1e-9
    print("check_core_coverage.py self-test: PASS")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true", help="run guard self-test")
    parser.add_argument("--collect", action="store_true", help="run full coverage pipeline")
    parser.add_argument("--report-only", action="store_true", help="reuse existing build artifacts")
    parser.add_argument("--source-dir", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--build-dir", type=Path, default=Path("build-coverage"))
    parser.add_argument("--threshold", type=float, default=98.0)
    args = parser.parse_args(argv)

    if args.self_test:
        self_test()
        return 0
    if not (args.collect or args.report_only):
        parser.error("specify --collect, --report-only, or --self-test")
    collect(args.source_dir, args.build_dir, args.threshold, report_only=args.report_only)
    return 0


if __name__ == "__main__":
    sys.exit(main())
