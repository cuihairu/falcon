#!/usr/bin/env python3
"""SDK-001: public SDK API vs internal implementation boundary guard.

Verifies that a consumer only directly includes installed public headers,
that public headers do not pull in uninstalled/internal source-tree headers,
and that every public header is self-contained when compiled against an
installed prefix alone.

Usage:
  python3 scripts/verify_sdk_public_headers.py --self-test
  python3 scripts/verify_sdk_public_headers.py --repo <root>
  python3 scripts/verify_sdk_public_headers.py --install <prefix> [--compile-check]
"""
import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PUBLIC_HEADERS = (
    "falcon/abi/sdk_abi.h",
    "falcon/capability_query.hpp",
    "falcon/download.hpp",
    "falcon/download_engine.hpp",
    "falcon/download_options.hpp",
    "falcon/download_output.hpp",
    "falcon/download_task.hpp",
    "falcon/event_listener.hpp",
    "falcon/exceptions.hpp",
    "falcon/falcon.hpp",
    "falcon/instance_config.hpp",
    "falcon/protocol_handler.hpp",
    "falcon/session_roles.hpp",
    "falcon/transfer_protocol.hpp",
    "falcon/types.hpp",
)
FORBIDDEN_PUBLIC_INCLUDES = (
    '"../', '"../../', "<falcon/daemon/", "<falcon/rpc/", "<falcon/drives/",
    "<falconnects/", "<apps/", "<libs/",
)
INCLUDE_RE = re.compile(r'^\s*#include\s*[<"]([^>"]+)[>"]', re.M)


def check_consumer_includes(main_cpp: str, cmake_txt: str) -> list[str]:
    errors: list[str] = []
    includes = INCLUDE_RE.findall(main_cpp)
    falcon = [inc for inc in includes if inc.startswith("falcon/")]
    if not falcon:
        errors.append("consumer must include installed <falcon/...> headers")
    for inc in falcon:
        if inc not in PUBLIC_HEADERS:
            errors.append(f"consumer includes non-public falcon header: <{inc}>")
    if "../" in main_cpp or "add_subdirectory(" in cmake_txt:
        errors.append("consumer references source-tree paths")
    return errors


def check_public_headers(headers: dict[str, str]) -> list[str]:
    errors: list[str] = []
    for name, text in headers.items():
        if name not in PUBLIC_HEADERS:
            errors.append(f"unexpected public header in check set: {name}")
        for inc in INCLUDE_RE.findall(text):
            for bad in FORBIDDEN_PUBLIC_INCLUDES:
                if inc.startswith(bad.strip('<>')) or bad in f'#include <{inc}>' or bad in f'#include "{inc}"':
                    errors.append(f"{name} leaks internal/include-tree-relative header: {inc}")
    return errors


def check_installed(prefix: Path, compile_check: bool = False) -> list[str]:
    errors: list[str] = []
    inc_root = prefix / "include"
    headers: dict[str, str] = {}
    for name in PUBLIC_HEADERS:
        path = inc_root / name
        if not path.is_file():
            errors.append(f"installed public header missing: {path}")
            continue
        headers[name] = path.read_text(encoding="utf-8", errors="replace")
    errors += check_public_headers(headers)
    if compile_check:
        errors += compile_self_contained(inc_root)
    return errors


def compile_self_contained(include_root: Path) -> list[str]:
    cxx = shutil.which("cl") or shutil.which("g++") or shutil.which("clang++")
    if not cxx:
        return ["no C++ compiler found for self-containment check"]
    is_msvc = Path(cxx).name.lower().startswith("cl")
    with tempfile.TemporaryDirectory(prefix="falcon-sdk001-") as tmp:
        tu = Path(tmp) / "public_api.cpp"
        tu.write_text("".join(f"#include <{h}>\n" for h in PUBLIC_HEADERS)
                      + "int main() { return 0; }\n", encoding="utf-8")
        cmd = ([cxx, "/nologo", "/std:c++17", "/utf-8", "/Zs", f"/I{include_root}", str(tu)]
               if is_msvc else
               [cxx, "-std=c++17", "-fsyntax-only", f"-I{include_root}", str(tu)])
        result = subprocess.run(cmd, capture_output=True, text=True,
                                encoding="utf-8", errors="replace")
        if result.returncode != 0:
            return [f"public header self-containment compile failed: {result.stdout} {result.stderr}"]
    return []


def repo_check(repo: Path) -> list[str]:
    errors: list[str] = []
    main_cpp = repo / "examples/sdk_minimal_http/main.cpp"
    cmake_txt = repo / "examples/sdk_minimal_http/CMakeLists.txt"
    if not main_cpp.is_file() or not cmake_txt.is_file():
        return ["missing examples/sdk_minimal_http consumer"]
    errors += check_consumer_includes(main_cpp.read_text(encoding="utf-8"),
                                      cmake_txt.read_text(encoding="utf-8"))
    include_roots = [repo / "libs/core/include", repo / "libs/download/include"]
    for name in PUBLIC_HEADERS:
        if not name.startswith("falcon/"):
            continue
        path = next((root / name for root in include_roots if (root / name).is_file()), None)
        if path is None:
            errors.append(f"source public header missing: {name}")
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        errors += check_public_headers({name: text})
    for impl in (repo / "libs/core/src").glob("*_impl.hpp"):
        installed = include_roots[0] / "falcon" / impl.name
        if installed.is_file():
            errors.append(f"internal implementation header is publicly installed: {installed}")
    return errors


def self_test() -> int:
    good_main = "#include <falcon/download.hpp>\n#include <chrono>\n"
    good_cmake = "find_package(Falcon CONFIG REQUIRED)\n"
    good_headers = {
        "falcon/download.hpp": "#include <falcon/download_engine.hpp>\n#include <memory>\n",
    }
    if check_consumer_includes(good_main, good_cmake) or check_public_headers(good_headers):
        print("SDK-001 selftest allow failed", file=sys.stderr)
        return 1
    bad = {
        "detail include": ("#include <falcon/detail/injection.hpp>\n", good_cmake),
        "internal daemon include": ("#include <falcon/daemon/daemon.hpp>\n", good_cmake),
        "source-tree relative": ('#include "../../libs/core/src/download_engine_impl.hpp"\n', good_cmake),
        "add_subdirectory": (good_main, good_cmake + "add_subdirectory(libs/core)\n"),
    }
    errors = 0
    for name, (main, cmake) in bad.items():
        if not check_consumer_includes(main, cmake):
            print(f"SDK-001 selftest forbid '{name}' not detected", file=sys.stderr)
            errors += 1
    bad_headers = {
        "daemon leak": {"falcon/download.hpp": "#include <falcon/daemon/daemon.hpp>\n"},
        "relative src leak": {"falcon/download.hpp": '#include "../src/download_engine_impl.hpp"\n'},
    }
    for name, headers in bad_headers.items():
        if not check_public_headers(headers):
            print(f"SDK-001 selftest forbid '{name}' not detected", file=sys.stderr)
            errors += 1
    total = len(bad) + len(bad_headers)
    if not errors:
        print(f"SDK-001 checker self-test: allow 2/2, forbid {total}/{total}")
    return errors


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", type=Path)
    ap.add_argument("--install", type=Path)
    ap.add_argument("--compile-check", action="store_true")
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    if args.self_test:
        return 1 if self_test() else 0
    failures: list[str] = []
    if args.repo:
        failures += repo_check(args.repo.resolve())
    if args.install:
        failures += check_installed(args.install.resolve(), args.compile_check)
    if not args.repo and not args.install:
        ap.error("specify --repo, --install or --self-test")
    for f in failures:
        print("SDK-001:", f, file=sys.stderr)
    if not failures:
        print("SDK-001 public/internal header boundary: clean")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
