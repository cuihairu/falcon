#!/usr/bin/env python3
"""Verify OpenWrt ipk versions never advertise an unpublished release.

The rolling nightly release previously shipped `luci-app-falcon_0.2.0-1_all.ipk`
because build-ipk.sh read the CLI development VERSION from apps/cli/CMakeLists.txt.
Nightly packages must use a non-release 0.0.0-nightly.<run> identifier; only a
formal release dispatch with an explicit tag may stamp a semver version.
"""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile


EXPECTED_PACKAGES = (
    "falcon",
    "luci-app-falcon",
    "app-meta-falcon",
)


def temp_root() -> Path:
    # Keep fixtures inside the workspace so restricted environments do not
    # block writes to the OS temp directory.
    root = Path(__file__).resolve().parent.parent / ".workbuddy" / "selftest-tmp"
    root.mkdir(parents=True, exist_ok=True)
    return root


def sh_path(path: Path) -> str:
    # Git Bash on Windows expects /c/... paths rather than C:\... when a
    # Windows Python process spawns the POSIX shell.
    text = path.resolve().as_posix()
    if len(text) >= 2 and text[1] == ":":
        text = "/" + text[0].lower() + text[2:]
    return text


def build_fixture(repo: Path, out: Path, run_number: str = "1234",
                  version_arg: str = "") -> dict[str, str]:
    bins = out / "bins"
    bins.mkdir(parents=True, exist_ok=True)
    for name in ("falcon-daemon", "falcon-cli"):
        (bins / name).write_bytes(b"fixture")
    packages = out / "packages"
    packages.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env["GITHUB_RUN_NUMBER"] = run_number
    command = [
        "sh", sh_path(repo / "packaging/openwrt/build-ipk.sh"),
        sh_path(bins), sh_path(packages), "--arch", "x86_64",
    ]
    if version_arg:
        command.extend(["--version", version_arg])
    subprocess.run(command, check=True, capture_output=True, text=True, env=env)
    return {path.name: str(path) for path in packages.glob("*.ipk")}


def read_control_version(ipk: Path) -> str:
    with tarfile.open(ipk, "r:gz") as outer:
        control = outer.extractfile("./control.tar.gz")
        if control is None:
            raise RuntimeError(f"control.tar.gz missing in {ipk}")
        with tarfile.open(fileobj=control, mode="r:gz") as inner:
            member = inner.extractfile("./control")
            if member is None:
                raise RuntimeError(f"control member missing in {ipk}")
            for line in member.read().decode("utf-8").splitlines():
                if line.startswith("Version: "):
                    return line.split(": ", 1)[1].strip()
    raise RuntimeError(f"Version field missing in {ipk}")


def read_manifest_version(ipk: Path) -> str:
    with tarfile.open(ipk, "r:gz") as outer:
        data = outer.extractfile("./data.tar.gz")
        if data is None:
            raise RuntimeError(f"data.tar.gz missing in {ipk}")
        with tarfile.open(fileobj=data, mode="r:gz") as inner:
            member = inner.extractfile("usr/lib/opkg/meta/falcon.json")
            if member is None:
                raise RuntimeError(f"falcon.json missing in {ipk}")
            return json.loads(member.read().decode("utf-8"))["version"]


def check_packages(ipks: dict[str, str], expected_rel: str,
                   expected_manifest: str) -> list[str]:
    errors = []
    for name in EXPECTED_PACKAGES:
        matches = [filename for filename in ipks
                   if filename.startswith(name + "_")]
        if len(matches) != 1:
            errors.append(f"expected one {name} ipk, got {matches}")
            continue
        filename = matches[0]
        expected = f"{name}_{expected_rel}_{'all' if name != 'falcon' else 'x86_64'}.ipk"
        if filename != expected:
            errors.append(f"wrong ipk filename: {filename} (expected {expected})")
        actual_version = read_control_version(Path(ipks[filename]))
        if actual_version != expected_rel:
            errors.append(f"{filename} control Version={actual_version} "
                          f"(expected {expected_rel})")
    meta = [filename for filename in ipks
            if filename.startswith("app-meta-falcon_")]
    if len(meta) == 1:
        actual_manifest = read_manifest_version(Path(ipks[meta[0]]))
        if actual_manifest != expected_manifest:
            errors.append(f"app-meta manifest version={actual_manifest} "
                          f"(expected {expected_manifest})")
    return errors


def check_repo(repo: Path) -> list[str]:
    script = (repo / "packaging/openwrt/build-ipk.sh").read_text(encoding="utf-8")
    errors = []
    if "apps/cli/CMakeLists.txt" in script:
        errors.append("build-ipk.sh must not read the CLI development VERSION")
    with tempfile.TemporaryDirectory(dir=temp_root()) as tmp:
        out = Path(tmp)
        nightly = build_fixture(repo, out / "nightly", run_number="1234")
        errors.extend(check_packages(nightly, "0.0.0-nightly.1234-1", "0.0.0"))
        formal = build_fixture(repo, out / "formal",
                               version_arg="v0.1.0")
        errors.extend(check_packages(formal, "0.1.0-1", "0.1.0"))
        bad = subprocess.run(
            ["sh", sh_path(repo / "packaging/openwrt/build-ipk.sh"),
             sh_path(out / "nightly/bins"), sh_path(out / "invalid"),
             "--arch", "x86_64", "--version", "nightly"],
            capture_output=True, text=True, check=False,
        )
        if bad.returncode == 0:
            errors.append("invalid --version was accepted")
    return errors


def self_test() -> int:
    repo = Path(__file__).resolve().parent.parent
    if check_repo(repo):
        print("OpenWrt ipk version self-test allow failed", file=sys.stderr)
        return 1
    forbids = {
        "unpublished-0.2.0": ("0.2.0-1", "0.2.0"),
        "unpublished-0.1.0": ("0.1.0-1", "0.1.0"),
        "wrong-manifest": ("0.0.0-nightly.1234-1", "0.2.0"),
    }
    with tempfile.TemporaryDirectory(dir=temp_root()) as tmp:
        nightly = build_fixture(repo, Path(tmp), run_number="1234")
        errors = 0
        for name, (rel, manifest) in forbids.items():
            if not check_packages(nightly, rel, manifest):
                print(f"OpenWrt ipk version self-test forbid '{name}' not detected",
                      file=sys.stderr)
                errors += 1
    if not errors:
        print("OpenWrt ipk version checker self-test: allow 1/1, "
              f"forbid {len(forbids)}/{len(forbids)}")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=Path)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        return 1 if self_test() else 0
    if args.repo is None:
        parser.error("specify --repo or --self-test")
    failures = check_repo(args.repo.resolve())
    for failure in failures:
        print("OpenWrt ipk version:", failure, file=sys.stderr)
    if not failures:
        print("OpenWrt ipk version: clean")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
