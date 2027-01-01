#!/usr/bin/env python3
"""SDK-022: standalone C++, C11 and mobile capability SDK examples guard.

Modes:
  --self-test                                checker allow/forbid unit tests
  --repo <root>                              static portability / closure checks
  --install <prefix> --work-dir <dir>        out-of-tree configure/build/run of
                                             all three consumer projects
  --run-build <build-dir> --work-dir <dir>   run the three in-tree built binaries

Usage in CTest:
  verify_sdk_language_examples.py --self-test
  verify_sdk_language_examples.py --repo <source-root>
  verify_sdk_language_examples.py --run-build <build-dir> --work-dir <dir>
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

EXAMPLES = {
    "cpp": Path("examples/sdk_minimal_http"),
    "c": Path("examples/sdk_c_abi"),
    "mobile": Path("examples/sdk_mobile_capabilities"),
}
INCLUDES = {
    "cpp": "#include <falcon/download.hpp>",
    "c": "#include <falcon/abi/sdk_abi.h>",
    "mobile": "#include <falcon/download.hpp>",
}
BANNED_CLOSURE = ("Qt6::", "falcon_daemon", "falcon_desktop", "falcon_connects",
                  "falcon_drives", "falcon_task_files", "falcon_account",
                  "falcon_swarm_client", "Falcon::daemon")

C_CMAKE = """# SDK-022: standalone pure C11 consumer against an installed Falcon package.
cmake_minimum_required(VERSION 3.15)
project(falcon_sdk_c_abi LANGUAGES C)

find_package(Falcon CONFIG REQUIRED)

add_executable(sdk_c_abi_example main.c)
set_target_properties(sdk_c_abi_example PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_link_libraries(sdk_c_abi_example PRIVATE Falcon::download)
if(MSVC)
    target_compile_options(sdk_c_abi_example PRIVATE /std:c11 /W4)
else()
    target_compile_options(sdk_c_abi_example PRIVATE -std=c11 -pedantic-errors -Wall -Wextra)
endif()

set(_closure_queue Falcon::download)
set(_closure_seen "")
while(_closure_queue)
    list(POP_FRONT _closure_queue _target)
    if(_target IN_LIST _closure_seen OR NOT TARGET "${_target}")
        continue()
    endif()
    list(APPEND _closure_seen "${_target}")
    get_target_property(_deps "${_target}" INTERFACE_LINK_LIBRARIES)
    if(_deps)
        foreach(_dep IN LISTS _deps)
            if(_dep MATCHES "^\\\\$<LINK_ONLY:([^>]+)>$")
                list(APPEND _closure_queue "${CMAKE_MATCH_1}")
            elseif(NOT _dep MATCHES "^\\\\$<")
                list(APPEND _closure_queue "${_dep}")
            endif()
        endforeach()
    endif()
endwhile()
string(REPLACE ";" "\\n" _closure_text "${_closure_seen}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/sdk_link_closure.txt" "${_closure_text}\\n")
"""

MOBILE_PROTOCOLS = "http"
MOBILE_PROBE_URLS = ",".join([
    "http://127.0.0.1:1/a.bin", "https://127.0.0.1:1/a.bin",
    "ftp://127.0.0.1:1/a.bin", "dav://127.0.0.1:1/a.bin",
    "metalink://127.0.0.1:1/a.bin", "thunder://AAAA",
    "ed2k://|file|a.bin|1|00000000000000000000000000000000|/",
])
EXPECTED_SIGNALS = {
    "cpp": "MOB-001 SDK minimal consumer OK",
    "c": "MOB-006 C ABI offline OK",
}

PROTOCOL_OPTIONS = {
    "FALCON_ENABLE_HTTP": "http",
    "FALCON_ENABLE_FTP": "ftp",
    "FALCON_ENABLE_WEBDAV": "webdav",
    "FALCON_ENABLE_METALINK": "metalink",
    "FALCON_ENABLE_BITTORRENT": "bittorrent",
    "FALCON_ENABLE_THUNDER": "thunder",
    "FALCON_ENABLE_QQDL": "qqdl",
    "FALCON_ENABLE_FLASHGET": "flashget",
    "FALCON_ENABLE_ED2K": "ed2k",
    "FALCON_ENABLE_SFTP": "sftp",
}


def expected_protocols_from_cache(build_dir: Path) -> str:
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        return MOBILE_PROTOCOLS
    text = cache.read_text(encoding="utf-8", errors="replace")
    enabled = []
    # The single HLS plugin option registers both manifest handlers.
    if re.search(r"^FALCON_ENABLE_HLS:BOOL=ON$", text, re.M):
        enabled.extend(("hls", "dash"))
    for option, protocol in PROTOCOL_OPTIONS.items():
        if re.search(rf"^{option}:BOOL=ON$", text, re.M):
            enabled.append(protocol)
    return ",".join(sorted(enabled)) or "http"


def check_example(key: str, cmake_txt: str, main_src: str) -> list[str]:
    errors: list[str] = []
    if "find_package(Falcon CONFIG REQUIRED)" not in cmake_txt:
        errors.append(f"{key}: missing find_package(Falcon CONFIG REQUIRED)")
    if "Falcon::download" not in cmake_txt:
        errors.append(f"{key}: must link Falcon::download")
    if "add_subdirectory(" in cmake_txt or "../" in cmake_txt:
        errors.append(f"{key}: references source-tree paths")
    if INCLUDES[key] not in main_src:
        errors.append(f"{key}: missing public header {INCLUDES[key]}")
    if key == "c":
        for bad in ("std::", "namespace ", "#include <vector>", "#include <string>", "using namespace"):
            if bad in main_src:
                errors.append(f"c: leaks C++ token {bad}")
    for inc in re.findall(r'^\s*#include\s*[<"]([^>"]+)[>"]', main_src, re.M):
        if inc.startswith("falcon/") and inc not in (
                "falcon/download.hpp", "falcon/download_engine.hpp",
                "falcon/exceptions.hpp", "falcon/abi/sdk_abi.h"):
            errors.append(f"{key}: unexpected falcon include <{inc}>")
    return errors


def check_closure(text: str, label: str) -> list[str]:
    errors: list[str] = []
    targets = [line.strip() for line in text.splitlines() if line.strip()]
    if "Falcon::download" not in targets:
        errors.append(f"{label}: closure missing Falcon::download")
    for bad in BANNED_CLOSURE:
        if any(bad in t for t in targets):
            errors.append(f"{label}: closure leaks banned target matching {bad}")
    return errors


def static_checks(repo: Path) -> list[str]:
    errors: list[str] = []
    for key, rel in EXAMPLES.items():
        cmake = repo / rel / "CMakeLists.txt"
        src = repo / rel / ("main.c" if key == "c" else "main.cpp")
        if key == "c":
            # The pure C target is declared in examples/CMakeLists.txt in-tree
            # and gets a generated standalone CMakeLists in out-of-tree mode.
            cmake_text = C_CMAKE
            in_tree = (repo / "examples" / "CMakeLists.txt").read_text(encoding="utf-8")
            if "add_executable(sdk_c_abi_example" not in in_tree:
                errors.append("c: in-tree examples/CMakeLists.txt missing sdk_c_abi_example")
        else:
            if not cmake.is_file():
                errors.append(f"missing standalone example CMakeLists: {rel}")
                continue
            cmake_text = cmake.read_text(encoding="utf-8")
        if not src.is_file():
            errors.append(f"missing standalone example source: {rel}")
            continue
        errors += check_example(key, cmake_text, src.read_text(encoding="utf-8"))
    if not errors:
        print("SDK-022 standalone C++ / C11 / mobile examples portability: clean")
    return errors


def env_with_path() -> dict:
    env = os.environ.copy()
    for name in ("PATH", "SYSTEMROOT", "TEMP", "TMP", "VCPKG_ROOT"):
        if name not in env:
            continue
    return env


def run_binary(binary: Path, args: list[str], cwd: Path, label: str) -> tuple[bool, str]:
    result = subprocess.run([str(binary)] + args, cwd=cwd, env=env_with_path(),
                            capture_output=True, text=True,
                            encoding="utf-8", errors="replace")
    combined = (result.stdout + "\n" + result.stderr).strip()
    signal = ("MOB-010 capabilities=" if label == "mobile"
              else EXPECTED_SIGNALS[label])
    if result.returncode != 0 or signal not in result.stdout:
        return False, f"{label} run failed ({result.returncode}): {combined[:900]}"
    return True, combined


def check_run_build(build_dir: Path, work_dir: Path) -> list[str]:
    errors: list[str] = []
    work_dir.mkdir(parents=True, exist_ok=True)
    binaries = {
        "cpp": build_dir / "bin" / ("sdk_minimal_http.exe" if os.name == "nt" else "sdk_minimal_http"),
        "c": build_dir / "bin" / ("sdk_c_abi_example.exe" if os.name == "nt" else "sdk_c_abi_example"),
        "mobile": build_dir / "bin" / ("sdk_mobile_capabilities.exe" if os.name == "nt" else "sdk_mobile_capabilities"),
    }
    names = {"cpp": "sdk_minimal_http", "c": "sdk_c_abi_example",
             "mobile": "sdk_mobile_capabilities"}
    for key, binary in binaries.items():
        if not binary.is_file():
            errors.append(f"missing built example binary: {binary}")
            continue
        closure = build_dir / "examples" / (names[key] + "_link_closure.txt")
        if closure.is_file():
            errors += check_closure(closure.read_text(encoding="utf-8"), key)
        args = ([expected_protocols_from_cache(build_dir), MOBILE_PROBE_URLS,
                 str(work_dir / "mob010-report.json")]
                if key == "mobile" else [])
        ok, log = run_binary(binary, args, work_dir, key)
        if not ok:
            errors.append(log)
    if not errors:
        print("SDK-022 in-tree examples runtime: C++ / C11 / mobile OK")
    return errors


def configure_build_run(src: Path, install: Path, work: Path, key: str,
                        expected_protocols: str) -> list[str]:
    errors: list[str] = []
    build = work / ("build-" + key)
    build.mkdir(parents=True, exist_ok=True)
    prefix_arg = str(install.resolve())
    prefix_paths = [prefix_arg]
    vcpkg = os.environ.get("VCPKG_ROOT")
    if not vcpkg and os.name == "nt":
        fallback = Path(os.environ.get("USERPROFILE", "")) / "vcpkg"
        if (fallback / "installed" / "x64-windows").is_dir():
            vcpkg = str(fallback)
    if vcpkg:
        triplet = (Path(vcpkg) / "installed" / "x64-windows").resolve()
        prefix_paths.append(str(triplet))
        cmd_extra = [f"-DOPENSSL_ROOT_DIR={triplet}"]
    else:
        cmd_extra = []
    cmd = ["cmake", "-S", str(src.resolve()), "-B", str(build),
           "-DCMAKE_PREFIX_PATH=" + ";".join(prefix_paths)] + cmd_extra
    if os.name == "nt":
        cmd += ["-DCMAKE_BUILD_TYPE=Release"]
    res = subprocess.run(cmd, capture_output=True, text=True,
                         encoding="utf-8", errors="replace")
    if res.returncode != 0:
        return [f"{key} configure failed: {(res.stdout + res.stderr)[-2500:]}"]
    build_cmd = ["cmake", "--build", str(build)]
    if os.name == "nt":
        build_cmd += ["--config", "Release"]
    res = subprocess.run(build_cmd, capture_output=True, text=True,
                         encoding="utf-8", errors="replace")
    if res.returncode != 0:
        return [f"{key} build failed: {(res.stdout + res.stderr)[-2500:]}"]
    closure = build / "sdk_link_closure.txt"
    if not closure.is_file():
        errors.append(f"{key}: missing sdk_link_closure.txt")
    else:
        errors += check_closure(closure.read_text(encoding="utf-8"), key)
    suffix = ".exe" if os.name == "nt" else ""
    binary_names = {
        "cpp": "sdk_minimal_http",
        "c": "sdk_c_abi_example",
        "mobile": "sdk_mobile_capabilities",
    }
    candidates = []
    for sub in ("", "bin", "Release", "Release/bin", "Debug", "Debug/bin"):
        candidates.append(build / sub / (binary_names[key] + suffix))
    binary = next((p for p in candidates if p.is_file()), None)
    if not binary:
        return errors + [f"{key}: built binary not found in {candidates}"]
    args = ([expected_protocols, MOBILE_PROBE_URLS, str(build / "mob010-report.json")]
            if key == "mobile" else [])
    ok, log = run_binary(binary, args, build, key)
    if not ok:
        errors.append(log)
    return errors


def check_install(install: Path, work_dir: Path, repo: Path,
                  expected_protocols: str) -> list[str]:
    errors: list[str] = []
    install = install.resolve()
    config_candidates = (install / "FalconConfig.cmake",
                         install / "lib" / "cmake" / "Falcon" / "FalconConfig.cmake")
    if not any(p.is_file() for p in config_candidates):
        return [f"installed FalconConfig.cmake not found under {install}"]
    work_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="falcon-sdk022-", dir=work_dir) as tmp:
        for key, rel in EXAMPLES.items():
            dest = Path(tmp) / key
            dest.mkdir()
            src = repo / rel
            if key == "c":
                shutil.copy2(src / "main.c", dest / "main.c")
                (dest / "CMakeLists.txt").write_text(C_CMAKE, encoding="utf-8")
            else:
                shutil.copy2(src / "CMakeLists.txt", dest / "CMakeLists.txt")
                shutil.copy2(src / "main.cpp", dest / "main.cpp")
            errors += configure_build_run(dest, install, dest, key, expected_protocols)
    if not errors:
        print("SDK-022 out-of-tree C++ / C11 / mobile consumers: build + run + closure OK")
    return errors


def self_test() -> int:
    with tempfile.TemporaryDirectory(prefix="falcon-sdk022-options-") as tmp:
        build = Path(tmp)
        for hls, expected in (("ON", "dash,hls,http"), ("OFF", "http")):
            (build / "CMakeCache.txt").write_text(
                f"FALCON_ENABLE_HTTP:BOOL=ON\nFALCON_ENABLE_HLS:BOOL={hls}\n", encoding="utf-8")
            if expected_protocols_from_cache(build) != expected:
                print("SDK-022 HLS/DASH option mapping failed", file=sys.stderr)
                return 1
    good_cmake = ("cmake_minimum_required(VERSION 3.15)\n"
                  "find_package(Falcon CONFIG REQUIRED)\n"
                  "add_executable(demo main.c)\n"
                  "target_link_libraries(demo PRIVATE Falcon::download)\n")
    good_cpp = "#include <falcon/download.hpp>\nint main() { return 0; }\n"
    good_c = "#include <falcon/abi/sdk_abi.h>\nint main(void) { return 0; }\n"
    if check_example("cpp", good_cmake, good_cpp) or check_example("c", good_cmake, good_c):
        print("SDK-022 self-test allow failed", file=sys.stderr)
        return 1
    bad_cases = [
        ("cpp add_subdirectory", "cpp", good_cmake + "add_subdirectory(libs/core)\n", good_cpp),
        ("c C++ leak", "c", good_cmake, good_c + "std::string s;\n"),
        ("mobile daemon include", "mobile", good_cmake, "#include <falcon/daemon/daemon.hpp>\n"),
        ("cpp missing find_package", "cpp", "target_link_libraries(demo PRIVATE Falcon::download)\n", good_cpp),
        ("cpp wrong target", "cpp", good_cmake.replace("Falcon::download", "Falcon::daemon_core"), good_cpp),
    ]
    failures = 0
    for name, key, cmake, src in bad_cases:
        if not check_example(key, cmake, src):
            print(f"SDK-022 self-test forbid '{name}' not detected", file=sys.stderr)
            failures += 1
    bad_closures = ["Falcon::download\nQt6::Core\n", "Falcon::download\nfalcon_daemon_core\n"]
    for text in bad_closures:
        if not check_closure(text, "self-test"):
            print("SDK-022 self-test forbid banned closure not detected", file=sys.stderr)
            failures += 1
    if not failures:
        print(f"SDK-022 checker self-test: allow 2/2, forbid {len(bad_cases) + len(bad_closures)}/{len(bad_cases) + len(bad_closures)}")
    return failures


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--repo", type=Path)
    ap.add_argument("--install", type=Path)
    ap.add_argument("--run-build", type=Path)
    ap.add_argument("--work-dir", type=Path)
    ap.add_argument("--expected-protocols", default=MOBILE_PROTOCOLS)
    args = ap.parse_args()
    if args.self_test:
        return 1 if self_test() else 0
    failures: list[str] = []
    if args.repo:
        failures += static_checks(args.repo.resolve())
    if args.run_build:
        if not args.work_dir:
            ap.error("--run-build requires --work-dir")
        failures += check_run_build(args.run_build.resolve(), args.work_dir.resolve())
    if args.install:
        if not args.work_dir or not args.repo:
            ap.error("--install requires --work-dir and --repo")
        failures += check_install(args.install, args.work_dir.resolve(),
                                  args.repo.resolve(), args.expected_protocols)
    if not (args.repo or args.run_build or args.install):
        ap.error("specify --self-test, --repo, --run-build or --install")
    for f in failures:
        print("SDK-022:", f, file=sys.stderr)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
