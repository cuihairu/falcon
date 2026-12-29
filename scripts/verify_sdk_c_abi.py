#!/usr/bin/env python3
"""MOB-006: versioned C ABI guard and pure-C runtime acceptance driver.

Modes:
  --self-test                         checker allow/forbid unit tests
  --repo <root>                       static ABI contract + pure C11 compile checks
  --run-example <binary> --work-dir <dir>
                                      loopback HTTP server + pure C consumer checks

Usage in CTest:
  verify_sdk_c_abi.py --self-test
  verify_sdk_c_abi.py --repo <source-root>
  verify_sdk_c_abi.py --run-example $<TARGET_FILE:sdk_c_abi_example> --work-dir <build>/mob006
"""
import argparse
import hashlib
import http.server
import re
import shutil
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

ABI_HEADER = Path("libs/download/include/falcon/abi/sdk_abi.h")
ABI_IMPL = Path("libs/download/src/sdk_abi.cpp")
C_EXAMPLE = Path("examples/sdk_c_abi/main.c")
PUBLIC_HEADERS_SCRIPT = Path("scripts/verify_sdk_public_headers.py")

REQUIRED_MACROS = (
    "FALCON_SDK_ABI_MAJOR", "FALCON_SDK_ABI_MINOR", "FALCON_SDK_ABI_VERSION",
    "FALCON_SDK_ABI_COMPATIBLE", "FALCON_SDK_ERR_STRUCT_TOO_SMALL",
    "FALCON_SDK_ERR_INCOMPATIBLE_ABI", "FALCON_SDK_TASK_SNAPSHOT_V1_SIZE",
    "FALCON_SDK_OK", "FALCON_SDK_ERR_INTERNAL",
)
REQUIRED_FUNCTIONS = (
    "falcon_sdk_abi_version", "falcon_sdk_abi_compatible", "falcon_sdk_error_string",
    "falcon_sdk_engine_create", "falcon_sdk_engine_destroy",
    "falcon_sdk_engine_supported_protocols", "falcon_sdk_engine_add_task",
    "falcon_sdk_engine_start_task", "falcon_sdk_engine_pause_task",
    "falcon_sdk_engine_resume_task", "falcon_sdk_engine_cancel_task",
    "falcon_sdk_engine_remove_task", "falcon_sdk_engine_discard_unstarted_task",
    "falcon_sdk_engine_wait_all", "falcon_sdk_engine_drain_for_shutdown",
    "falcon_sdk_engine_snapshot", "falcon_sdk_engine_snapshot_count",
    "falcon_sdk_engine_snapshots", "falcon_sdk_engine_register_callbacks",
    "falcon_sdk_engine_unregister_callbacks", "falcon_sdk_free",
    "falcon_sdk_string_free", "falcon_sdk_string_array_free",
    "falcon_sdk_snapshot_array_free",
)
FORBIDDEN_HEADER_TOKENS = ("std::", "namespace ", "template<", "#include <vector>",
                           "#include <string>", "#include <memory>")


def check_contract(header: str, impl: str, example: str) -> list[str]:
    errors: list[str] = []
    for macro in REQUIRED_MACROS:
        if not re.search(rf"#define\s+{macro}\b", header):
            errors.append(f"ABI header missing macro {macro}")
    for fn in REQUIRED_FUNCTIONS:
        if not re.search(rf"\b{fn}\s*\(", header):
            errors.append(f"ABI header missing function {fn}")
        if not re.search(rf"\b{fn}\s*\(", impl):
            errors.append(f"ABI implementation missing function {fn}")
    for bad in FORBIDDEN_HEADER_TOKENS:
        if bad in header:
            errors.append(f"ABI header leaks C++ token: {bad}")
    if "extern \"C\" {" not in header:
        errors.append("ABI header missing extern \"C\" guard")
    if "uint32_t size;" not in header:
        errors.append("ABI struct layout missing leading size field")
    if "catch (...)" not in impl:
        errors.append("ABI implementation missing catch-all exception barrier")
    if "valid_utf8" not in impl:
        errors.append("ABI implementation missing UTF-8 validation")
    if "falcon_sdk_engine_unregister_callbacks" not in example or "no_callbacks_after_unregister" not in example:
        errors.append("pure C example must exercise callback deregistration")
    return errors


def c_compiler() -> tuple[list[str], bool] | None:
    cc = shutil.which("cl") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        return None
    is_msvc = Path(cc).name.lower().startswith("cl")
    return [cc], is_msvc


def compile_c(tu: Path, include_dir: Path, *, syntax_only: bool = True) -> tuple[bool, str]:
    found = c_compiler()
    if not found:
        return False, "no C compiler found"
    _, is_msvc = found
    cc = found[0][0]
    if is_msvc:
        cmd = [cc, "/nologo", "/std:c11", "/W4", "/WX", "/utf-8",
               f"/I{include_dir}"]
        cmd += ["/Zs"] if syntax_only else ["/c"]
        cmd += [str(tu)]
    else:
        cmd = [cc, "-std=c11", "-pedantic-errors", "-Wall", "-Wextra", "-Werror",
               f"-I{include_dir}"]
        cmd += ["-fsyntax-only"] if syntax_only else ["-c"]
        cmd += [str(tu)]
    result = subprocess.run(cmd, capture_output=True, text=True,
                            encoding="utf-8", errors="replace")
    return result.returncode == 0, (result.stdout + result.stderr).strip()


LEGACY_CALLER = r"""/* V1-only C11 caller: compiles against the versioned header using only v1 fields. */
#include <falcon/abi/sdk_abi.h>
#include <string.h>

typedef struct v1_snapshot {
    uint32_t size;
    uint64_t task_id;
    int32_t status;
    int32_t priority;
    uint64_t downloaded_bytes;
    uint64_t total_bytes;
    uint64_t speed;
    float progress;
    falcon_sdk_str url;
    falcon_sdk_str output_path;
    falcon_sdk_str error_message;
} v1_snapshot;

int legacy_probe(falcon_sdk_engine* engine, uint64_t id) {
    v1_snapshot snap;
    memset(&snap, 0, sizeof(snap));
    snap.size = sizeof(snap);
    if (snap.size != FALCON_SDK_TASK_SNAPSHOT_V1_SIZE) return -1;
    int32_t rc = falcon_sdk_engine_snapshot(
        engine, id, (falcon_sdk_task_snapshot*)&snap);
    if (rc != FALCON_SDK_OK) return rc;
    falcon_sdk_string_free(snap.url);
    falcon_sdk_string_free(snap.output_path);
    falcon_sdk_string_free(snap.error_message);
    return snap.status == FALCON_SDK_STATUS_PENDING ? 0 : 1;
}
"""


def static_checks(repo: Path) -> list[str]:
    errors: list[str] = []
    header = repo / ABI_HEADER
    impl = repo / ABI_IMPL
    example = repo / C_EXAMPLE
    for p in (header, impl, example):
        if not p.is_file():
            errors.append(f"missing MOB-006 file: {p}")
    if errors:
        return errors

    errors += check_contract(header.read_text(encoding="utf-8"),
                             impl.read_text(encoding="utf-8"),
                             example.read_text(encoding="utf-8"))

    # SDK-001 public header whitelist must include the C ABI header.
    whitelist = (repo / PUBLIC_HEADERS_SCRIPT).read_text(encoding="utf-8")
    if '"falcon/abi/sdk_abi.h"' not in whitelist:
        errors.append("SDK-001 public header whitelist missing falcon/abi/sdk_abi.h")

    with tempfile.TemporaryDirectory(prefix="falcon-mob006-") as tmp:
        tmp_path = Path(tmp)
        inc = tmp_path / "include" / "falcon" / "abi"
        inc.mkdir(parents=True)
        shutil.copy2(header, inc / "sdk_abi.h")
        for name, source in (("sdk_abi.h", f'#include <falcon/abi/sdk_abi.h>\nint main(void) {{ return (int)falcon_sdk_abi_version() == 0; }}\n'),
                             ("legacy_v1.c", LEGACY_CALLER),
                             ("example.c", example.read_text(encoding="utf-8"))):
            tu = tmp_path / name
            tu.write_text(source, encoding="utf-8")
            ok, log = compile_c(tu, tmp_path / "include")
            if not ok:
                errors.append(f"pure C11 compile failed for {name}: {log[:600]}")
    if not errors:
        print("MOB-006 ABI contract + pure C11 / legacy V1 caller compile: clean")
    return errors


class PayloadHandler(http.server.BaseHTTPRequestHandler):
    payloads: dict[str, bytes] = {}

    def do_GET(self) -> None:
        body = self.payloads.get(self.path)
        if body is None:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Accept-Ranges", "bytes")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, fmt: str, *args) -> None:
        return


def run_example(binary: Path, work_dir: Path) -> list[str]:
    errors: list[str] = []
    binary = binary.resolve()
    if not binary.is_file():
        return [f"missing C ABI example binary: {binary}"]
    work_dir.mkdir(parents=True, exist_ok=True)
    for stale in ("mob006-first.bin", "mob006-second.bin"):
        (work_dir / stale).unlink(missing_ok=True)
    first = b"MOB-006-C-ABI-PAYLOAD-FIRST-" + bytes(range(256)) * 128
    second = b"MOB-006-C-ABI-PAYLOAD-SECOND-" + bytes(range(256)) * 64
    PayloadHandler.payloads = {"/first.bin": first, "/second.bin": second}
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), PayloadHandler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        base = f"http://127.0.0.1:{server.server_port}"
        env = None
        for name in ("PATH", "SYSTEMROOT", "TEMP", "TMP"):
            if name in __import__("os").environ:
                env = env or {}
                env[name] = __import__("os").environ[name]

        offline = subprocess.run([str(binary)], cwd=work_dir, env=env,
                                 capture_output=True, text=True,
                                 encoding="utf-8", errors="replace")
        if offline.returncode != 0 or "MOB-006 C ABI offline OK" not in offline.stdout:
            errors.append(f"offline C ABI checks failed ({offline.returncode}): "
                          f"{offline.stdout} {offline.stderr}")

        download = subprocess.run(
            [str(binary), base + "/first.bin", str(work_dir), base + "/second.bin"],
            cwd=work_dir, env=env, capture_output=True, text=True,
            encoding="utf-8", errors="replace")
        if download.returncode != 0 or "MOB-006 C ABI download OK" not in download.stdout:
            errors.append(f"download C ABI checks failed ({download.returncode}): "
                          f"{download.stdout} {download.stderr}")
        else:
            outputs = re.findall(r"^MOB-006 output=(.+)$", download.stdout, re.M)
            if not outputs:
                errors.append("C ABI example did not report output path")
            else:
                first_path = Path(outputs[0].strip())
                if not first_path.is_file() or hashlib.sha256(first_path.read_bytes()).hexdigest() != hashlib.sha256(first).hexdigest():
                    errors.append(f"first download payload mismatch: {first_path}")
                second_path = work_dir / "mob006-second.bin"
                if not second_path.is_file() or hashlib.sha256(second_path.read_bytes()).hexdigest() != hashlib.sha256(second).hexdigest():
                    errors.append(f"second download payload mismatch: {second_path}")
        if not errors:
            print("MOB-006 pure C runtime: offline + 2 loopback downloads + callback deregistration OK")
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)
    return errors


def self_test() -> int:
    macros = "\n".join(f"#define {m} 1" for m in REQUIRED_MACROS)
    decls = "\n".join(f"int32_t {fn}(void);" for fn in REQUIRED_FUNCTIONS)
    good_header = (f"#include <stdint.h>\n{macros}\n"
                   "typedef struct falcon_sdk_task_snapshot { uint32_t size; } falcon_sdk_task_snapshot;\n"
                   '#ifdef __cplusplus\nextern "C" {\n#endif\n'
                   f"{decls}\n"
                   "#ifdef __cplusplus\n}\n#endif\n")
    impls = "\n".join(f"int32_t {fn}(void) {{ return 0; }}" for fn in REQUIRED_FUNCTIONS)
    good_impl = (impls + "\ncatch (...) { return FALCON_SDK_ERR_INTERNAL; }\n"
                 "bool valid_utf8() { return true; }\n")
    good_example = "falcon_sdk_engine_unregister_callbacks();\nno_callbacks_after_unregister\n"
    if check_contract(good_header, good_impl, good_example):
        print("MOB-006 self-test allow failed", file=sys.stderr)
        return 1
    forbids = [
        ("cpp header", good_header + "namespace falcon { }\n", good_impl, good_example),
        ("missing size", good_header.replace("uint32_t size;", "uint32_t other;"), good_impl, good_example),
        ("missing catch", good_header, "int32_t f() { return 0; }\n", good_example),
        ("missing utf8", good_header, "catch (...) {}\n", good_example),
        ("missing unregister", good_header, good_impl, "int main(void) { return 0; }\n"),
    ]
    failures = 0
    for name, h, i, e in forbids:
        if not check_contract(h, i, e):
            print(f"MOB-006 self-test forbid '{name}' not detected", file=sys.stderr)
            failures += 1
    if not failures:
        print(f"MOB-006 checker self-test: allow 1/1, forbid {len(forbids)}/{len(forbids)}")
    return failures


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--repo", type=Path)
    ap.add_argument("--run-example", type=Path)
    ap.add_argument("--work-dir", type=Path)
    args = ap.parse_args()
    if args.self_test:
        return 1 if self_test() else 0
    failures: list[str] = []
    if args.repo:
        failures += static_checks(args.repo.resolve())
    if args.run_example:
        if not args.work_dir:
            ap.error("--run-example requires --work-dir")
        failures += run_example(args.run_example, args.work_dir.resolve())
    if not args.repo and not args.run_example:
        ap.error("specify --self-test, --repo or --run-example")
    for f in failures:
        print("MOB-006:", f, file=sys.stderr)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
