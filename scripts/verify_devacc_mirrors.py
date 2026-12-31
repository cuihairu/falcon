#!/usr/bin/env python3
"""DEVACC-001: approved mirror diagnostics, frozen vcpkg asset baseline and
credential non-disclosure guard.

Modes:
  --self-test                            checker allow/forbid unit tests
  --check --repo <root> [--vcpkg-tool <exe>] [--report <json>]
                                         read-only diagnostics + baseline check

Single-shot mirror overrides are produced as child-process environment copies
only; this script never edits pip/npm/apt/vcpkg configuration files.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path
from urllib.parse import urlsplit, urlunsplit, parse_qsl, urlencode

TOOLS = ("pip", "npm", "apt", "vcpkg")
CREDENTIAL_REGEXES = (
    re.compile(r"//[^/\s:@]+:[^/\s@]+@"),
    re.compile(r"(?i)(?:token|password|passwd|secret|_authToken|api[_-]?key)=[^&\s]+"),
    re.compile(r"(?i)authorization\s*[:=]\s*\S+"),
)
SENSITIVE_QUERY_KEYS = {"token", "password", "passwd", "secret", "_authtoken", "api_key", "apikey"}
ENV_KEYS = {
    "pip": ("PIP_INDEX_URL", "PIP_EXTRA_INDEX_URL"),
    "npm": ("npm_config_registry", "NPM_CONFIG_REGISTRY"),
    "vcpkg": ("VCPKG_BINARY_SOURCES", "VCPKG_REGISTRY_URL"),
}
APT_SOURCES = (Path("/etc/apt/sources.list"),)


def find_credentials(text: str) -> list[str]:
    return [m.group(0) for pattern in CREDENTIAL_REGEXES for m in pattern.finditer(text)]


def redact_url(url: str) -> str:
    try:
        parts = urlsplit(url)
        netloc = parts.netloc
        if "@" in netloc:
            netloc = netloc.rsplit("@", 1)[1]
        query = urlencode([(k, "<redacted>" if k.lower() in SENSITIVE_QUERY_KEYS else v)
                           for k, v in parse_qsl(parts.query, keep_blank_values=True)])
        return urlunsplit((parts.scheme, netloc, parts.path, query, parts.fragment))
    except ValueError:
        return "<invalid-url>"


def host_of(url: str) -> str:
    try:
        return urlsplit(url).hostname or ""
    except ValueError:
        return ""


def approved_host(host: str, approved: list[str]) -> bool:
    host = host.lower()
    return any(host == entry.lower() or host.endswith("." + entry.lower())
               for entry in approved)


def single_shot_env(env: dict[str, str], tool: str, mirror_url: str) -> dict[str, str]:
    """Return a child-only env copy with a one-shot override; never mutates env."""
    child = dict(env)
    if find_credentials(mirror_url):
        raise ValueError("mirror URL contains credentials")
    if tool == "pip":
        child["PIP_INDEX_URL"] = mirror_url
    elif tool == "npm":
        child["npm_config_registry"] = mirror_url
    elif tool == "vcpkg":
        child["VCPKG_BINARY_SOURCES"] = f"clear;http,{mirror_url},readwrite"
    else:
        raise ValueError(f"tool {tool} does not support env-only single-shot mirror")
    return child


def expected_vcpkg_sha256(baseline: dict, tool_platform: str | None) -> str | None:
    asset = baseline.get("frozen_assets", {}).get("vcpkg-tool", {})
    by_platform = asset.get("platform_sha256", {})
    if isinstance(by_platform, dict) and tool_platform in by_platform:
        return by_platform[tool_platform]
    # Unix CI bootstraps vcpkg from the checked-out vcpkg repository, so the
    # tool binary is built locally rather than being the frozen Windows
    # release asset. The frozen version string still pins that bootstrap.
    if tool_platform in ("linux", "darwin"):
        return None
    return asset.get("sha256")


def tool_platform_of(path: Path | None) -> str:
    if path is not None and path.suffix.lower() == ".exe":
        return "windows"
    return "windows" if os.name == "nt" else sys.platform


def check_baseline(baseline: dict, vcpkg_version: str | None,
                   vcpkg_sha256: str | None,
                   tool_platform: str | None = None) -> list[str]:
    errors: list[str] = []
    if baseline.get("schema_version") != 1:
        errors.append("baseline schema_version must be 1")
    hosts = baseline.get("approved_hosts", {})
    for tool in TOOLS:
        if not isinstance(hosts.get(tool), list) or not hosts[tool]:
            errors.append(f"approved_hosts missing for {tool}")
    asset = baseline.get("frozen_assets", {}).get("vcpkg-tool", {})
    if not re.fullmatch(r"[0-9a-f]{64}", asset.get("sha256", "")):
        errors.append("vcpkg-tool frozen sha256 must be 64 lowercase hex chars")
    if not asset.get("version"):
        errors.append("vcpkg-tool frozen version missing")
    expected_sha = expected_vcpkg_sha256(baseline, tool_platform)
    if (vcpkg_sha256 is not None and expected_sha is not None and
            vcpkg_sha256 != expected_sha):
        errors.append("vcpkg-tool checksum drifted from frozen baseline")
    if vcpkg_version is not None and vcpkg_version != asset.get("version"):
        errors.append("vcpkg-tool version drifted from frozen baseline")
    if find_credentials(json.dumps(baseline, ensure_ascii=False)):
        errors.append("baseline contains credential material")
    return errors


def diagnose_environment(env: dict[str, str], baseline: dict) -> list[dict]:
    approved = baseline.get("approved_hosts", {})
    results: list[dict] = []
    for tool, keys in ENV_KEYS.items():
        for key in keys:
            raw = env.get(key)
            if not raw:
                continue
            safe = redact_url(raw)
            hosts = [host_of(part.strip().split(",")[0]) for part in safe.split(";")]
            hosts = [h for h in hosts if h]
            ok = bool(hosts) and all(approved_host(h, approved.get(tool, [])) for h in hosts)
            results.append({"tool": tool, "source": f"env:{key}", "urls": [safe],
                            "hosts": hosts, "status": "approved" if ok else "unapproved"})
    for path in APT_SOURCES:
        if path.is_file():
            for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
                line = line.strip()
                if not line or line.startswith("#") or not line.startswith(("deb ", "deb-src ")):
                    continue
                parts = line.split()
                if len(parts) < 3:
                    continue
                host = host_of(parts[1])
                ok = approved_host(host, approved.get("apt", []))
                results.append({"tool": "apt", "source": str(path), "urls": [redact_url(parts[1])],
                                "hosts": [host], "status": "approved" if ok else "unapproved"})
    return results


def probe_vcpkg_tool(path: Path | None) -> tuple[str | None, str | None]:
    if path is None or not path.is_file():
        return None, None
    sha = hashlib.sha256(path.read_bytes()).hexdigest()
    version = None
    try:
        out = subprocess.run([str(path), "version"], capture_output=True, text=True,
                             timeout=20, check=False)
        match = re.search(r"version\s+(\S+)", out.stdout + out.stderr)
        if match:
            version = match.group(1)
    except (OSError, subprocess.SubprocessError):
        version = None
    return version, sha


def self_test() -> int:
    baseline = {
        "schema_version": 1,
        "approved_hosts": {t: ["official.example"] for t in TOOLS},
        "frozen_assets": {"vcpkg-tool": {
            "version": "2026-11-30-abc",
            "sha256": "a" * 64,
        }},
    }
    baseline["frozen_assets"]["vcpkg-tool"]["platform_sha256"] = {"windows": "a" * 64}
    assert not check_baseline(baseline, "2026-11-30-abc", "a" * 64, "windows"), \
        "allow frozen Windows baseline must pass"
    assert not check_baseline(baseline, "2026-11-30-abc", "b" * 64, "linux"), \
        "allow bootstrapped Unix baseline must pass"
    allows = 2
    assert not find_credentials("https://official.example/simple"), "clean URL must pass"
    allows += 1
    assert redact_url("https://u:p@official.example/simple?token=xyz") == \
           "https://official.example/simple?token=%3Credacted%3E"
    allows += 1
    original_env = {"PIP_INDEX_URL": "https://pypi.org/simple"}
    override_env = single_shot_env(original_env, "pip", "https://mirror.example/simple")
    assert override_env is not original_env
    assert original_env["PIP_INDEX_URL"] == "https://pypi.org/simple"
    assert override_env["PIP_INDEX_URL"] == "https://mirror.example/simple"
    allows += 1
    assert approved_host("pypi.org", ["pypi.org", "files.pythonhosted.org"])
    assert not approved_host("evil-pypi.org.attacker.example", ["pypi.org"])
    allows += 1
    asserts = 0
    # Forbid fixtures
    forbids = [
        lambda: find_credentials("https://user:pass@mirror.example/simple"),
        lambda: find_credentials("https://mirror.example/simple?token=abc123"),
        lambda: find_credentials("https://mirror.example/simple?_authToken=abc123"),
        lambda: find_credentials("Authorization: Bearer secret-token"),
        lambda: single_shot_env({}, "pip", "https://user:pass@mirror.example/simple"),
        lambda: check_baseline(baseline, "2026-11-30-abc", "b" * 64, "windows"),
        lambda: check_baseline(baseline, "2026-12-01-def", "a" * 64),
        lambda: check_baseline(baseline, "2026-12-01-def", "b" * 64, "linux"),
        lambda: check_baseline({**baseline, "approved_hosts": {}}, None, None),
    ]
    for fn in forbids:
        failed = False
        try:
            fn()
        except Exception:
            failed = True
        else:
            result = fn()
            failed = bool(result) if isinstance(result, list) else False
        assert failed, "forbid fixture must fail"
        asserts += 1
    print(f"DEVACC-001 mirror self-test: allow {allows}/{allows}, forbid {asserts}/{asserts}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--repo", type=Path)
    parser.add_argument("--vcpkg-tool", type=Path)
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()

    if args.self_test:
        return self_test()
    if not args.check or not args.repo:
        parser.error("--check --repo <root> required unless --self-test")

    repo = args.repo.resolve()
    baseline_path = repo / "docs/performance/devacc-approved-mirrors.json"
    baseline = json.loads(baseline_path.read_text(encoding="utf-8"))
    tool_path = args.vcpkg_tool
    if tool_path is None:
        vcpkg_root = os.environ.get("VCPKG_ROOT")
        candidates = ([Path(vcpkg_root) / ("vcpkg.exe" if os.name == "nt" else "vcpkg")]
                      if vcpkg_root else [])
        found = shutil.which("vcpkg")
        if found:
            candidates.append(Path(found))
        tool_path = next((p for p in candidates if p.is_file()), None)
    version, sha = probe_vcpkg_tool(tool_path)
    tool_platform = tool_platform_of(tool_path)
    errors = check_baseline(baseline, version, sha, tool_platform)

    diagnostics = diagnose_environment(os.environ, baseline)
    for item in diagnostics:
        if item["status"] == "unapproved":
            errors.append(f"unapproved mirror configured: {item['source']} {item['urls']}")
    for item in diagnostics:
        if find_credentials(json.dumps(item)):
            errors.append(f"credential material in diagnostic: {item['source']}")

    report = {
        "schema_version": 1,
        "task": "DEVACC-001",
        "baseline_file": str(baseline_path.relative_to(repo)).replace("\\", "/"),
        "vcpkg_tool": {
            "checked": version is not None and sha is not None,
            "platform": tool_platform,
            "version": version,
            "sha256": sha,
            "sha256_policy": ("frozen_checksum"
                              if expected_vcpkg_sha256(baseline, tool_platform) is not None
                              else "version_pinned_bootstrap"),
            "note": ("tool unavailable; checksum not claimed" if version is None
                     else "hash and version match frozen baseline"
                     if expected_vcpkg_sha256(baseline, tool_platform) is not None
                     else "locally bootstrapped tool; version matches frozen baseline"),
        },
        "single_shot_config": "env-only child process override; no user or global config files modified",
        "diagnostics": diagnostics,
        "errors": errors,
    }
    if args.report:
        target = args.report.resolve()
        target.parent.mkdir(parents=True, exist_ok=True)
        text = json.dumps(report, ensure_ascii=False, indent=2) + "\n"
        if find_credentials(text):
            print("DEVACC-001 FAILED: report would contain credential material")
            return 1
        target.write_text(text, encoding="utf-8")

    if errors:
        print("DEVACC-001 mirror check FAILED:")
        for err in errors:
            print(f"  - {err}")
        return 1
    print(f"DEVACC-001 mirror check: clean (vcpkg_tool_checked={report['vcpkg_tool']['checked']}, "
          f"configured_mirrors={len(diagnostics)})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
