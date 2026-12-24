#!/usr/bin/env python3
"""DLC-104k: verify legacy bridge removal and test adapter not installed."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def main() -> int:
    repo = Path(sys.argv[1]).resolve()
    core_bin = Path(sys.argv[2]).resolve()
    cmake_exe = sys.argv[3]

    bridge = repo / "libs/protocols/plugins/legacy_session_bridge.hpp"
    pub_test = repo / "libs/core/include/falcon/legacy_test_session.hpp"
    unit_shim = repo / "libs/core/tests/unit/legacy_test_session.hpp"
    for p in (bridge, pub_test, unit_shim):
        if p.exists():
            print(f"FAIL: unexpected file still exists: {p}", file=sys.stderr)
            return 1

    prod_dirs = [
        "libs/core/src", "libs/core/include", "libs/protocols/plugins",
        "libs/protocols/src", "apps/cli/src", "apps/daemon/src",
    ]
    needles = ("legacy_session_bridge", "make_legacy_provider_session",
               "run_legacy_session", "LegacyProviderTransferSession")
    for rel in prod_dirs:
        for p in (repo / rel).rglob("*"):
            if p.suffix.lower() not in (".cpp", ".hpp", ".h", ".cc"):
                continue
            text = p.read_text(encoding="utf-8", errors="ignore")
            for needle in needles:
                if needle in text:
                    print(f"FAIL: {p} still references {needle}", file=sys.stderr)
                    return 1

    tmp_prefix = Path(tempfile.mkdtemp(prefix="falcon-104k-install-"))
    try:
        cmd = [cmake_exe, f"-DCMAKE_INSTALL_PREFIX={tmp_prefix}",
               "-DCMAKE_INSTALL_CONFIG_NAME=Release",
               "-P", str(core_bin / "cmake_install.cmake")]
        res = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        if res.returncode != 0:
            print("cmake install failed:\n" + res.stdout + res.stderr, file=sys.stderr)
            return 1
        inc = tmp_prefix / "include" / "falcon"
        if not (inc / "download_engine.hpp").is_file():
            print("FAIL: core headers were not installed to temp prefix", file=sys.stderr)
            return 1
        if (inc / "legacy_test_session.hpp").exists():
            print("FAIL: legacy_test_session.hpp was installed into public headers",
                  file=sys.stderr)
            return 1
    finally:
        shutil.rmtree(tmp_prefix, ignore_errors=True)

    print("DLC-104k check OK: legacy bridge removed, test adapter not installed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
