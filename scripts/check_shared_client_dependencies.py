#!/usr/bin/env python3
"""ARCH-026: verify reusable clients are declared as independent targets and
consumed explicitly (no post-hoc root wiring / implicit link).

Usage:
  --repo <root>    check the real repository
  --self-test      validate the checker against allow and forbid fixtures
"""
import argparse
import re
import sys
from pathlib import Path


def check_repo(root: Path) -> list[str]:
    errors: list[str] = []

    def read(rel: str) -> str:
        path = root / rel
        if not path.is_file():
            errors.append(f"missing file: {rel}")
            return ""
        return path.read_text(encoding="utf-8", errors="replace")

    clients = read("libs/clients/CMakeLists.txt")
    top = read("CMakeLists.txt")
    daemon = read("apps/daemon/CMakeLists.txt")
    cli = read("apps/cli/CMakeLists.txt")
    accountd = read("apps/accountd/CMakeLists.txt")
    swarmd = read("apps/swarmd/CMakeLists.txt")

    for target in ("falcon_account_device_client", "falcon_swarm_client"):
        if not re.search(rf"add_library\s*\(\s*{target}\b", clients):
            errors.append(f"libs/clients must declare {target}")

    # Independent declaration: app subdirectories must not re-define clients.
    if re.search(r"add_library\s*\(\s*falcon_account_device_client\b", accountd):
        errors.append("apps/accountd must not define falcon_account_device_client")
    if re.search(r"add_library\s*\(\s*falcon_swarm_client\b", swarmd):
        errors.append("apps/swarmd must not define falcon_swarm_client")

    pos_clients = top.find("add_subdirectory(libs/clients)")
    pos_apps = top.find("add_subdirectory(apps/")
    if pos_clients < 0:
        errors.append("root must add_subdirectory(libs/clients)")
    elif pos_apps >= 0 and pos_clients > pos_apps:
        errors.append("libs/clients must be added before apps/")

    # No post-hoc wiring in the root build script.
    for pattern in (
        r"target_link_libraries\s*\(\s*falcon-daemon[^\n]*falcon_(?:account_device|swarm)_client",
        r"target_link_libraries\s*\(\s*falcon-cli[^\n]*falcon_swarm_client",
        r"target_compile_definitions\s*\(\s*falcon-(?:daemon|cli)[^\n]*FALCON_HAS_(?:ACCOUNT|SWARM)",
    ):
        if re.search(pattern, top):
            errors.append(f"root must not wire reusable client post-hoc: {pattern}")

    # Consumer declarations: every capability macro must be guarded by the
    # matching TARGET check and explicit link in the consumer's own file.
    consumers = [
        (daemon, "falcon-daemon", "falcon_account_device_client", "FALCON_HAS_ACCOUNT"),
        (daemon, "falcon-daemon", "falcon_swarm_client", "FALCON_HAS_SWARM"),
        (cli, "falcon-cli", "falcon_swarm_client", "FALCON_HAS_SWARM"),
    ]
    for text, exe, target, macro in consumers:
        block = re.search(
            rf"if\s*\(\s*TARGET\s+{re.escape(target)}\s*\)\s*\n(.*?)\n\s*endif\s*\(\s*\)",
            text, re.S)
        if not block:
            errors.append(f"{exe}: missing if(TARGET {target}) guard")
            continue
        body = block.group(1)
        if not re.search(rf"target_link_libraries\s*\(\s*{re.escape(exe)}[^\n]*{re.escape(target)}", body):
            errors.append(f"{exe}: missing explicit link to {target}")
        if not re.search(rf"target_compile_definitions\s*\(\s*{re.escape(exe)}[^\n]*{re.escape(macro)}", body):
            errors.append(f"{exe}: missing {macro} definition alongside {target}")
        # Macro must not appear anywhere else (would leak without link).
        outside = text.replace(block.group(0), "")
        if re.search(rf"target_compile_definitions\s*\(\s*{re.escape(exe)}[^\n]*{re.escape(macro)}", outside):
            errors.append(f"{exe}: {macro} defined outside if(TARGET {target})")

    return errors


def self_test() -> int:
    import tempfile

    allow = {
        "libs/clients/CMakeLists.txt": (
            "add_library(falcon_account_device_client STATIC a.cpp)\n"
            "add_library(falcon_swarm_client STATIC b.cpp)\n"),
        "CMakeLists.txt": "add_subdirectory(libs/clients)\nadd_subdirectory(apps/daemon)\n",
        "apps/daemon/CMakeLists.txt": (
            "if(TARGET falcon_account_device_client)\n"
            "  target_link_libraries(falcon-daemon PRIVATE falcon_account_device_client)\n"
            "  target_compile_definitions(falcon-daemon PRIVATE FALCON_HAS_ACCOUNT=1)\n"
            "endif()\n"
            "if(TARGET falcon_swarm_client)\n"
            "  target_link_libraries(falcon-daemon PRIVATE falcon_swarm_client)\n"
            "  target_compile_definitions(falcon-daemon PRIVATE FALCON_HAS_SWARM=1)\n"
            "endif()\n"),
        "apps/cli/CMakeLists.txt": (
            "if(TARGET falcon_swarm_client)\n"
            "  target_link_libraries(falcon-cli PRIVATE falcon_swarm_client)\n"
            "  target_compile_definitions(falcon-cli PRIVATE FALCON_HAS_SWARM=1)\n"
            "endif()\n"),
        "apps/accountd/CMakeLists.txt": "# client moved\n",
        "apps/swarmd/CMakeLists.txt": "# client moved\n",
    }
    forbid_cases = [
        ("post-hoc root wiring", {"CMakeLists.txt": allow["CMakeLists.txt"] +
            "\nif(TARGET falcon-daemon AND TARGET falcon_swarm_client)\n"
            "  target_link_libraries(falcon-daemon PRIVATE falcon_swarm_client)\n"
            "endif()\n"}),
        ("macro without link", {"apps/cli/CMakeLists.txt":
            "target_compile_definitions(falcon-cli PRIVATE FALCON_HAS_SWARM=1)\n"
            + allow["apps/cli/CMakeLists.txt"]}),
        ("client defined in app", {"apps/swarmd/CMakeLists.txt":
            "add_library(falcon_swarm_client STATIC x.cpp)\n"}),
        ("clients after apps", {"CMakeLists.txt":
            "add_subdirectory(apps/daemon)\nadd_subdirectory(libs/clients)\n"}),
    ]
    with tempfile.TemporaryDirectory() as td:
        root = Path(td)
        for rel, content in allow.items():
            (root / rel).parent.mkdir(parents=True, exist_ok=True)
            (root / rel).write_text(content, encoding="utf-8")
        errs = check_repo(root)
        if errs:
            print("self-test allow fixture failed:", errs, file=sys.stderr)
            return 1
        for name, overrides in forbid_cases:
            for rel, content in overrides.items():
                (root / rel).write_text(content, encoding="utf-8")
            errs = check_repo(root)
            if not errs:
                print(f"self-test forbid fixture '{name}' was not detected", file=sys.stderr)
                return 1
            for rel, content in allow.items():
                (root / rel).write_text(content, encoding="utf-8")
    print("ARCH-026 checker self-test: allow 1/1, forbid %d/%d" %
          (len(forbid_cases), len(forbid_cases)))
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo")
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    if not args.repo:
        ap.error("specify --repo or --self-test")
    errors = check_repo(Path(args.repo))
    if errors:
        for err in errors:
            print("ARCH-026:", err, file=sys.stderr)
        return 1
    print("ARCH-026 shared client dependency direction: clean")
    return 0


if __name__ == "__main__":
    sys.exit(main())
