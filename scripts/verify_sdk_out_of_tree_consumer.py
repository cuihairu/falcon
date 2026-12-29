#!/usr/bin/env python3
"""SDK-012: verify a third-party consumer builds out of the Falcon source tree.

The consumer project in examples/sdk_minimal_http is copied to an independent
directory with no access to the Falcon source tree and built only against an
installed Falcon package (CMAKE_PREFIX_PATH). This script checks install
package completeness, source-tree independence, and optionally performs the
actual configure/build/run cycle.

Usage:
  python3 scripts/verify_sdk_out_of_tree_consumer.py --self-test
  python3 scripts/verify_sdk_out_of_tree_consumer.py --repo <root> --check-install <prefix>
  python3 scripts/verify_sdk_out_of_tree_consumer.py --repo <root> --out-of-tree <prefix> \
      [--extra-prefix <dir>] [--build-dir <dir>]
"""
import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REQUIRED_INSTALL_FILES = (
    "lib/cmake/Falcon/FalconConfig.cmake",
    "lib/cmake/Falcon/FalconTargets.cmake",
    "include/falcon/download.hpp",
    "include/falcon/download_engine.hpp",
)
REQUIRED_CONSUMER_FILES = ("CMakeLists.txt", "main.cpp")
SOURCE_TREE_LEAKS = ("../..", "Workspaces/falcon", "add_subdirectory(")
EXPECTED_RUN_MARKER = "MOB-001 SDK minimal consumer OK"


def check_consumer_portability(repo: Path) -> list[str]:
    errors: list[str] = []
    consumer = repo / "examples" / "sdk_minimal_http"
    for name in REQUIRED_CONSUMER_FILES:
        path = consumer / name
        if not path.is_file():
            errors.append(f"missing consumer file: {path}")
            continue
        text = path.read_text(encoding="utf-8")
        for leak in SOURCE_TREE_LEAKS:
            if leak in text:
                errors.append(f"consumer {name} leaks source-tree dependency: {leak}")
    if (consumer / "CMakeLists.txt").is_file():
        cmake = (consumer / "CMakeLists.txt").read_text(encoding="utf-8")
        if "find_package(Falcon CONFIG REQUIRED)" not in cmake:
            errors.append("consumer must resolve Falcon via find_package(CONFIG)")
    return errors


def check_install(prefix: Path) -> list[str]:
    errors = []
    for rel in REQUIRED_INSTALL_FILES:
        if not (prefix / rel).is_file():
            errors.append(f"install prefix missing {rel}")
    return errors


def run_out_of_tree(repo: Path, prefix: Path, extra_prefix: Path | None,
                    build_dir: Path | None) -> list[str]:
    errors = check_consumer_portability(repo) + check_install(prefix)
    if errors:
        return errors
    temp_root = Path(tempfile.mkdtemp(prefix="falcon-sdk012-"))
    work = temp_root / "thirdparty_consumer"
    work.mkdir()
    source = repo / "examples" / "sdk_minimal_http"
    for name in REQUIRED_CONSUMER_FILES:
        shutil.copy2(source / name, work / name)
    build = build_dir if build_dir else temp_root / "build"
    build.mkdir(parents=True, exist_ok=True)
    prefixes = [str(prefix)]
    if extra_prefix:
        prefixes.append(str(extra_prefix))
    cmake_args = [
        "cmake", "-S", str(work), "-B", str(build), "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        f"-DCMAKE_PREFIX_PATH={';'.join(prefixes)}",
    ]
    if extra_prefix:
        cmake_args.append(f"-DOPENSSL_ROOT_DIR={extra_prefix}")
    try:
        for cmd in (cmake_args, ["cmake", "--build", str(build)]):
            result = subprocess.run(cmd, capture_output=True, text=True,
                                    encoding="utf-8", errors="replace")
            if result.returncode != 0:
                errors.append(f"command failed: {' '.join(cmd)}\n{result.stdout}\n{result.stderr}")
                return errors
        exe = build / ("sdk_minimal_http.exe" if sys.platform == "win32" else "sdk_minimal_http")
        if not exe.is_file():
            errors.append(f"consumer executable missing: {exe}")
            return errors
        result = subprocess.run([str(exe)], capture_output=True, text=True,
                                encoding="utf-8", errors="replace")
        if result.returncode != 0 or EXPECTED_RUN_MARKER not in result.stdout:
            errors.append(f"consumer run failed ({result.returncode}): {result.stdout} {result.stderr}")
            return errors
        closure = build / "sdk_link_closure.txt"
        if not closure.is_file():
            errors.append("consumer did not emit sdk_link_closure.txt")
            return errors
        from verify_sdk_minimal_consumer import check_closure_text
        errors += check_closure_text(closure.read_text(encoding="utf-8"))
        print("SDK-012 out-of-tree consumer OK:", result.stdout.strip())
        return errors
    finally:
        if not build_dir:
            shutil.rmtree(temp_root, ignore_errors=True)


def self_test() -> int:
    good = ("cmake_minimum_required(VERSION 3.15)\n"
            "find_package(Falcon CONFIG REQUIRED)\n"
            "target_link_libraries(thirdparty PRIVATE Falcon::download)\n")
    errors = 0
    # Direct validation on sample text via a temporary consumer layout.
    with tempfile.TemporaryDirectory(prefix="falcon-sdk012-selftest-") as tmp:
        repo = Path(tmp)
        consumer = repo / "examples" / "sdk_minimal_http"
        consumer.mkdir(parents=True)
        (consumer / "CMakeLists.txt").write_text(good, encoding="utf-8")
        (consumer / "main.cpp").write_text("#include <falcon/download.hpp>\n", encoding="utf-8")
        if check_consumer_portability(repo):
            print("SDK-012 selftest allow failed", file=sys.stderr)
            errors += 1
        for name, leak in (("add_subdirectory", "add_subdirectory(../../libs/core)"),
                           ("relative path", "../../../libs/download"),
                           ("absolute repo path", "Workspaces/falcon")):
            (consumer / "CMakeLists.txt").write_text(good + f"# {leak}\n", encoding="utf-8")
            if not check_consumer_portability(repo):
                print(f"SDK-012 selftest forbid '{name}' not detected", file=sys.stderr)
                errors += 1
        (consumer / "CMakeLists.txt").write_text(good, encoding="utf-8")
        (consumer / "CMakeLists.txt").unlink()
        if not check_consumer_portability(repo):
            print("SDK-012 selftest forbid 'missing CMakeLists' not detected", file=sys.stderr)
            errors += 1
    if not errors:
        print("SDK-012 checker self-test: allow 1/1, forbid 4/4")
    return errors


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", type=Path)
    ap.add_argument("--check-install", type=Path)
    ap.add_argument("--out-of-tree", type=Path)
    ap.add_argument("--extra-prefix", type=Path)
    ap.add_argument("--build-dir", type=Path)
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    if args.self_test:
        return 1 if self_test() else 0
    failures: list[str] = []
    if args.repo:
        failures += check_consumer_portability(args.repo.resolve())
    if args.check_install:
        failures += check_install(args.check_install.resolve())
    if args.out_of_tree:
        if not args.repo:
            ap.error("--out-of-tree requires --repo")
        failures += run_out_of_tree(args.repo.resolve(), args.out_of_tree.resolve(),
                                    args.extra_prefix.resolve() if args.extra_prefix else None,
                                    args.build_dir.resolve() if args.build_dir else None)
    if not (args.repo or args.check_install or args.out_of_tree):
        ap.error("specify --repo, --check-install, --out-of-tree or --self-test")
    for f in failures:
        print("SDK-012:", f, file=sys.stderr)
    if not failures:
        print("SDK-012 out-of-tree consumer contract: clean")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
