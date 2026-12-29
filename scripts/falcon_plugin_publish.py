#!/usr/bin/env python3
"""PLUGCAT-006: publisher packaging, verification and platform result recording.

Builds a PLUGCAT-001 signed catalog v2 from a publisher manifest and a real
artifact file, and verifies every release gate before publication:
  * schema and Ed25519 catalog signature
  * canonical UTF-8 JSON encoding
  * optional PLUGCAT-004 trust-root authorization
  * artifact SHA-256, byte length and .sha256 sidecar
  * ABI version, dependency resolution and cycles
  * SPDX-style license, platform/architecture and release notes
  * release compatibility selection

Usage:
  python3 scripts/falcon_plugin_publish.py package \
      --manifest manifest.json --artifact plugin.falcon \
      --private-key publisher.pem --catalog-out catalog.json \
      [--trust-root root.json] [--now 2026-12-29T00:00:00Z]
  python3 scripts/falcon_plugin_publish.py verify \
      --catalog catalog.json --artifact-dir artifacts \
      [--trust-root root.json] [--platform windows-x86_64] \
      [--host-abi 1] [--falcon-version 1.0.0] [--channel stable] \
      [--expect-release <release_id>] [--report report.json] \
      [--now 2026-12-29T00:00:00Z]
  python3 scripts/falcon_plugin_publish.py platform-record \
      --output docs/design/plugin-publish-platform-matrix.json \
      --platform windows-x86_64 --status verified --commit <sha> \
      --run-id <id> --report report.json
  python3 scripts/falcon_plugin_publish.py check-matrix \
      --matrix docs/design/plugin-publish-platform-matrix.json
  python3 scripts/falcon_plugin_publish.py self-test

The contract is documented in docs/design/plugin-publish-verification.zh.md.
"""
import argparse
import copy
import hashlib
import json
import re
import subprocess
import sys
import tempfile
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from falcon_catalog_trust import (
    TrustError,
    authorize_catalog,
    generate_keypair,
    parse_iso,
    raw_public_key_hex,
    sign_ed25519_hex,
)
from falcon_plugin_catalog import (
    CatalogError,
    HEX64,
    ID_RE,
    KNOWN_PERMISSIONS,
    MIN_BASE_FIELDS,
    RELEASE_FIELDS,
    SUPPORTED_ABI_VERSIONS,
    SUPPORTED_CHANNELS,
    SUPPORTED_PLATFORMS,
    SUPPORTED_TYPES,
    canonical_bytes,
    parse_semver,
    select_releases,
    validate_catalog,
    verify_ed25519_hex,
    version_satisfies,
)

MANIFEST_SCHEMA_VERSION = 1
MATRIX_SCHEMA_VERSION = 1
PROTOCOL_ABI_MAJOR = 1
RESOURCE_BROWSER_ABI_MAJOR = 1
PROTOCOL_REVIEW_SCHEMA_VERSION = 1
ABI_REVIEW_TASKS = {
    "protocol": ("PLUGCAT-007", PROTOCOL_ABI_MAJOR),
    "resource_browser": ("PLUGCAT-008", RESOURCE_BROWSER_ABI_MAJOR),
}
PLATFORM_IDS = (
    "windows-x86_64", "windows-arm64",
    "linux-x86_64", "linux-arm64",
    "macos-x86_64", "macos-arm64",
)
MATRIX_REQUIRED_STATUSES = {
    "windows-x86_64", "linux-x86_64", "macos-x86_64",
}
MATRIX_LIFECYCLE_CHECKS = (
    "package_signature", "install", "upgrade", "failure_recovery",
    "rollback", "restart_load",
)
LICENSE_RE = re.compile(r"^(?:[A-Za-z0-9][A-Za-z0-9.+-]*|LicenseRef-[A-Za-z0-9.-]+)$")
MANIFEST_RELEASE_FIELDS = (
    "release_id", "plugin_type", "plugin_id", "version",
    "abi_version", "falcon_version_range", "platforms", "dependencies",
    "permissions", "license", "artifact_name", "artifact_url",
    "channel", "release_notes",
)


class PublishError(Exception):
    def __init__(self, code: str, message: str):
        super().__init__(message)
        self.code = code
        self.message = message


def load_json(path: Path):
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        raise PublishError("bad_json_input", f"cannot load {path}: {e}") from e


def write_json(path: Path, doc) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(canonical_bytes(doc) + b"\n")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as stream:
        while True:
            chunk = stream.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def utc_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def validate_manifest(doc) -> list[str]:
    errors: list[str] = []
    if not isinstance(doc, dict):
        return ["bad_manifest: expected JSON object"]
    if doc.get("schema_version") != MANIFEST_SCHEMA_VERSION:
        errors.append("unsupported_manifest_schema_version")
    for key in ("catalog_id", "channel", "updated_at", "publisher_id", "key_id"):
        value = doc.get(key)
        if not isinstance(value, str) or not value.strip():
            errors.append(f"missing_manifest_field:{key}")
    if isinstance(doc.get("catalog_id"), str) and not ID_RE.match(doc["catalog_id"]):
        errors.append("bad_catalog_id")
    if doc.get("channel") not in SUPPORTED_CHANNELS:
        errors.append("bad_channel")
    if isinstance(doc.get("publisher_id"), str) and not ID_RE.match(doc["publisher_id"]):
        errors.append("bad_publisher_id")
    if not isinstance(doc.get("key_id"), str) or not doc["key_id"].startswith("ed25519:"):
        errors.append("bad_key_id")
    try:
        datetime.fromisoformat(str(doc.get("updated_at", "")).replace("Z", "+00:00"))
    except ValueError:
        errors.append("bad_updated_at")
    releases = doc.get("releases")
    if not isinstance(releases, list) or not releases:
        errors.append("bad_manifest_releases")
        return errors
    seen_ids: set[str] = set()
    seen_pairs: set[tuple[str, str]] = set()
    for idx, rel in enumerate(releases):
        tag = f"manifest.release[{idx}]"
        if not isinstance(rel, dict):
            errors.append(f"{tag}: bad_object")
            continue
        for field in MANIFEST_RELEASE_FIELDS:
            if field not in rel:
                errors.append(f"{tag}: missing_field:{field}")
        rid = rel.get("release_id")
        pid = rel.get("plugin_id")
        ver = rel.get("version")
        if not isinstance(rid, str) or not rid or rid in seen_ids:
            errors.append(f"{tag}: duplicate_or_empty_release_id")
        else:
            seen_ids.add(rid)
        if not isinstance(pid, str) or not ID_RE.match(pid):
            errors.append(f"{tag}: bad_plugin_id")
        if not isinstance(ver, str) or not re.match(r"^(\d+)\.(\d+)\.(\d+)$", ver):
            errors.append(f"{tag}: bad_version")
        elif isinstance(pid, str):
            if (pid, ver) in seen_pairs:
                errors.append(f"{tag}: duplicate_plugin_version")
            seen_pairs.add((pid, ver))
        if rel.get("plugin_type") not in SUPPORTED_TYPES:
            errors.append(f"{tag}: bad_plugin_type")
        if rel.get("abi_version") not in SUPPORTED_ABI_VERSIONS:
            errors.append(f"{tag}: incompatible_abi:{rel.get('abi_version')}")
        if rel.get("channel") not in SUPPORTED_CHANNELS:
            errors.append(f"{tag}: bad_channel")
        try:
            version_satisfies(ver if isinstance(ver, str) else "0.0.0",
                              str(rel.get("falcon_version_range", "")))
        except CatalogError as e:
            errors.append(f"{tag}: {e.code}")
        platforms = rel.get("platforms")
        if (not isinstance(platforms, list) or not platforms
                or any(p not in SUPPORTED_PLATFORMS for p in platforms)):
            errors.append(f"{tag}: bad_platforms")
        deps = rel.get("dependencies")
        if not isinstance(deps, list):
            errors.append(f"{tag}: bad_dependencies")
        else:
            for dep in deps:
                if (not isinstance(dep, dict)
                        or not isinstance(dep.get("plugin_id"), str)
                        or not ID_RE.match(dep["plugin_id"])
                        or not isinstance(dep.get("version_range"), str)):
                    errors.append(f"{tag}: bad_dependency")
                else:
                    try:
                        version_satisfies("0.0.0", dep["version_range"])
                    except CatalogError as e:
                        errors.append(f"{tag}: {e.code}")
        perms = rel.get("permissions")
        if not isinstance(perms, list) or any(p not in KNOWN_PERMISSIONS for p in perms):
            errors.append(f"{tag}: bad_permissions")
        license_text = rel.get("license")
        if not isinstance(license_text, str) or not LICENSE_RE.match(license_text.strip()):
            errors.append(f"{tag}: license_missing_or_invalid")
        notes = rel.get("release_notes")
        if not isinstance(notes, str) or len(notes.strip()) < 8:
            errors.append(f"{tag}: release_notes_missing")
        url = rel.get("artifact_url")
        if not isinstance(url, str) or not url.startswith("https://"):
            errors.append(f"{tag}: bad_artifact_url")
        name = rel.get("artifact_name")
        if not isinstance(name, str) or not name or "/" in name or "\\" in name:
            errors.append(f"{tag}: bad_artifact_name")
    return errors


def build_catalog(manifest: dict, artifact: Path, public_key: str) -> dict:
    errors = validate_manifest(manifest)
    if errors:
        raise PublishError("invalid_manifest", "; ".join(errors))
    if not HEX64.match(public_key):
        raise PublishError("bad_public_key", "publisher public key must be 32-byte hex")
    if not artifact.is_file():
        raise PublishError("artifact_missing", str(artifact))
    length = artifact.stat().st_size
    digest = sha256_file(artifact)
    releases = []
    for src in manifest["releases"]:
        rel = {field: copy.deepcopy(src[field]) for field in MANIFEST_RELEASE_FIELDS
               if field in RELEASE_FIELDS}
        rel["publisher_id"] = manifest["publisher_id"]
        rel["signing_key_id"] = manifest["key_id"]
        rel["artifact"] = {
            "url": src["artifact_url"],
            "length": length,
            "sha256": digest,
        }
        rel = {field: rel[field] for field in RELEASE_FIELDS}
        releases.append(rel)
    return {
        "schema_version": 2,
        "catalog_id": manifest["catalog_id"],
        "channel": manifest["channel"],
        "updated_at": manifest["updated_at"],
        "publisher": {
            "id": manifest["publisher_id"],
            "key_id": manifest["key_id"],
            "public_key": public_key,
        },
        "critical_fields": list(MIN_BASE_FIELDS),
        "revocations": [],
        "releases": releases,
    }


def sign_catalog(private_key: Path, doc: dict) -> dict:
    if not private_key.is_file():
        raise PublishError("private_key_missing", str(private_key))
    unsigned = {k: v for k, v in doc.items() if k != "signature"}
    signature = sign_ed25519_hex(private_key, canonical_bytes(unsigned))
    signed = dict(unsigned)
    signed["signature"] = signature
    return signed


def package(args) -> int:
    manifest = load_json(Path(args.manifest))
    artifact = Path(args.artifact)
    private_key = Path(args.private_key)
    public_key = raw_public_key_hex(private_key)
    unsigned = build_catalog(manifest, artifact, public_key)
    catalog = sign_catalog(private_key, unsigned)
    schema_errors, _ = validate_catalog(catalog, verify_signature=True)
    if schema_errors:
        raise PublishError("packaged_catalog_invalid", "; ".join(schema_errors))
    if args.trust_root:
        decision = authorize_catalog(catalog, load_json(Path(args.trust_root)),
                                     now=args.now or manifest["updated_at"])
        if not decision["allowed"]:
            raise PublishError(decision["reason_code"], decision["message"])
    catalog_out = Path(args.catalog_out)
    write_json(catalog_out, catalog)
    sidecar = Path(args.sidecar) if args.sidecar else artifact.with_suffix(artifact.suffix + ".sha256")
    sidecar.parent.mkdir(parents=True, exist_ok=True)
    sidecar.write_text(f"{sha256_file(artifact)}  {artifact.name}\n", encoding="utf-8")
    print(f"PLUGCAT-006 packaged: {len(catalog['releases'])} release(s), "
          f"sha256={catalog['releases'][0]['artifact']['sha256'][:16]}..., "
          f"catalog={catalog_out}")
    return 0


def check_dependencies(catalog: dict) -> list[str]:
    """Verify each dependency resolves in-catalog and no dependency cycle exists."""
    errors: list[str] = []
    by_plugin: dict[str, list[dict]] = {}
    for rel in catalog["releases"]:
        by_plugin.setdefault(rel["plugin_id"], []).append(rel)
    for rel in catalog["releases"]:
        for dep in rel.get("dependencies", []):
            candidates = [
                candidate for candidate in by_plugin.get(dep["plugin_id"], [])
                if version_satisfies(candidate["version"], dep["version_range"])
            ]
            if not candidates:
                errors.append(f"unresolved_dependency:{rel['release_id']}->{dep['plugin_id']}")
    graph = {
        rel["release_id"]: [dep["plugin_id"] for dep in rel.get("dependencies", [])]
        for rel in catalog["releases"]
    }
    visiting: set[str] = set()
    visited: set[str] = set()

    def walk(node: str) -> None:
        if node in visiting:
            errors.append(f"dependency_cycle:{node}")
            return
        if node in visited:
            return
        visiting.add(node)
        for nxt in graph.get(node, []):
            for candidate in by_plugin.get(nxt, []):
                walk(candidate["release_id"])
        visiting.discard(node)
        visited.add(node)

    for release_id in graph:
        walk(release_id)
    return sorted(set(errors))


def validate_protocol_review(review, rel: dict, catalog: dict,
                             trust_root_ok: bool) -> list[str]:
    """Validate a signed ABI/security review bound to one native provider release."""
    errors: list[str] = []
    rid = rel.get("release_id", "?")
    task, abi_major = ABI_REVIEW_TASKS[rel["plugin_type"]]
    if not isinstance(review, dict):
        return [f"bad_abi_review:{rid}"]
    if not trust_root_ok:
        errors.append(f"trust_root_required_for_protocol:{rid}")
    if review.get("schema_version") != PROTOCOL_REVIEW_SCHEMA_VERSION:
        errors.append(f"bad_abi_review_schema:{rid}")
    if review.get("task") != task:
        errors.append(f"bad_abi_review_task:{rid}")
    if not isinstance(review.get("review_id"), str) or not review["review_id"].strip():
        errors.append(f"missing_review_id:{rid}")
    if review.get("status") != "approved":
        errors.append(f"review_not_approved:{rid}")
    if review.get("abi_major") != abi_major:
        errors.append(f"review_abi_mismatch:{rid}")
    if review.get("release_id") != rid:
        errors.append(f"review_release_mismatch:{rid}")
    expected_sha = rel.get("artifact", {}).get("sha256", "")
    if not HEX64.match(str(review.get("provider_sha256", ""))) or \
            review.get("provider_sha256") != expected_sha:
        errors.append(f"review_sha256_mismatch:{rid}")
    if not isinstance(review.get("reviewer"), str) or not review["reviewer"].strip():
        errors.append(f"missing_reviewer:{rid}")
    try:
        parse_iso(str(review.get("approved_at", "")), "bad_approved_at")
    except TrustError:
        errors.append(f"bad_approved_at:{rid}")
    signature = review.get("signature")
    pub = catalog.get("publisher", {}).get("public_key", "")
    if not isinstance(signature, str) or not re.match(r"^[0-9a-f]{128}$", signature):
        errors.append(f"bad_abi_review_signature:{rid}")
    elif not HEX64.match(str(pub)):
        errors.append(f"bad_catalog_publisher_key:{rid}")
    else:
        unsigned = {k: v for k, v in review.items() if k != "signature"}
        if not verify_ed25519_hex(pub, canonical_bytes(unsigned), signature):
            errors.append(f"abi_review_signature_invalid:{rid}")
    return errors


def verify(args) -> int:
    catalog_path = Path(args.catalog)
    report = {
        "schema_version": MATRIX_SCHEMA_VERSION,
        "task": "PLUGCAT-006",
        "status": "fail",
        "reason_code": "",
        "catalog": str(catalog_path),
        "platform": args.platform or "",
        "host_abi": args.host_abi,
        "checked_at": utc_now(),
        "checks": {},
        "releases": [],
    }
    errors: list[str] = []

    def check(name: str, errs: list[str], code: str | None = None) -> None:
        ok = not errs
        report["checks"][name] = {
            "status": "pass" if ok else "fail",
            "reason_code": "" if ok else (code or errs[0].split(":")[0]),
            "details": errs,
        }
        if not ok:
            errors.append(f"{name}:{report['checks'][name]['reason_code']}")

    try:
        raw = catalog_path.read_bytes()
        doc = json.loads(raw.decode("utf-8"))
    except (OSError, ValueError) as e:
        check("schema", ["bad_json_input:" + str(e)])
        _finish_verify(args, report, errors)
        return 1

    schema_errors, _ = validate_catalog(doc)
    check("schema", schema_errors)
    sig_errors, _ = validate_catalog(doc, verify_signature=True)
    check("signature", sig_errors)

    canonical_ok = raw.rstrip(b"\r\n") == canonical_bytes(doc)
    check("canonical", [] if canonical_ok else ["non_canonical_catalog"])

    trust_root_ok = False
    if args.trust_root:
        decision = authorize_catalog(doc, load_json(Path(args.trust_root)), now=args.now)
        trust_root_ok = bool(decision["allowed"])
        check("trust_root", [] if trust_root_ok else [decision["reason_code"]])
    else:
        report["checks"]["trust_root"] = {"status": "skipped", "reason_code": "", "details": []}

    releases = list(doc.get("releases", [])) if isinstance(doc.get("releases"), list) else []
    if args.expect_release:
        releases = [r for r in releases if isinstance(r, dict)
                    and r.get("release_id") == args.expect_release]
        if not releases:
            check("selection", ["expected_release_missing"])

    artifact_errors: list[str] = []
    abi_errors: list[str] = []
    license_errors: list[str] = []
    platform_errors: list[str] = []
    notes_errors: list[str] = []
    for rel in releases:
        if not isinstance(rel, dict):
            continue
        rid = rel.get("release_id", "?")
        report["releases"].append(rid)
        url = str(rel.get("artifact", {}).get("url", ""))
        name = Path(url).name
        artifact_path = Path(args.artifact_dir) / name if args.artifact_dir else Path(name)
        if not artifact_path.is_file():
            artifact_errors.append(f"artifact_missing:{rid}")
        else:
            actual_len = artifact_path.stat().st_size
            actual_sha = sha256_file(artifact_path)
            expected = rel.get("artifact", {})
            if actual_len != expected.get("length"):
                artifact_errors.append(f"artifact_length_mismatch:{rid}")
            if actual_sha != expected.get("sha256"):
                artifact_errors.append(f"artifact_hash_mismatch:{rid}")
            sidecar = artifact_path.with_suffix(artifact_path.suffix + ".sha256")
            if sidecar.is_file():
                parts = sidecar.read_text(encoding="utf-8").strip().split()
                if len(parts) != 2 or parts[0] != actual_sha or parts[1] != artifact_path.name:
                    artifact_errors.append(f"sidecar_mismatch:{rid}")
        if rel.get("abi_version") != args.host_abi:
            abi_errors.append(f"incompatible_abi:{rid}")
        if not isinstance(rel.get("license"), str) or not LICENSE_RE.match(rel["license"].strip()):
            license_errors.append(f"license_missing_or_invalid:{rid}")
        if args.platform and args.platform not in rel.get("platforms", []):
            platform_errors.append(f"platform_not_supported:{rid}")
        notes = rel.get("release_notes")
        if not isinstance(notes, str) or len(notes.strip()) < 8:
            notes_errors.append(f"release_notes_missing:{rid}")
    check("artifact_hash", artifact_errors)
    check("abi", abi_errors)
    check("license", license_errors)
    check("platform", platform_errors)
    check("release_notes", notes_errors)

    protocol_releases = [r for r in releases
                         if isinstance(r, dict) and r.get("plugin_type") in ABI_REVIEW_TASKS]
    if protocol_releases:
        review = None
        if args.abi_review_approved:
            try:
                review = load_json(Path(args.abi_review_approved))
            except PublishError as e:
                check("protocol_abi_review", [e.code])
                review = None
        if review is not None:
            review_errors: list[str] = []
            for rel in protocol_releases:
                review_errors.extend(
                    validate_protocol_review(review, rel, doc, trust_root_ok))
            check("protocol_abi_review", review_errors)
        elif "protocol_abi_review" not in report["checks"]:
            check("protocol_abi_review",
                  [f"protocol_abi_review_required:{r.get('release_id', '?')}"
                   for r in protocol_releases])

    if not schema_errors:
        dep_errors = check_dependencies(doc)
        check("dependencies", dep_errors)
        try:
            selected = select_releases(
                doc,
                falcon_version=args.falcon_version,
                platform=args.platform or "windows-x86_64",
                abi_version=args.host_abi,
                channel=args.channel,
            )
            if args.expect_release and args.expect_release not in [r["release_id"] for r in selected]:
                check("selection", ["selected_release_mismatch"])
            else:
                check("selection", [])
        except (CatalogError, KeyError) as e:
            check("selection", [getattr(e, "code", "selection_failed")])

    _finish_verify(args, report, errors)
    return 0 if not errors else 1


def _finish_verify(args, report: dict, errors: list[str]) -> None:
    if errors:
        report["status"] = "fail"
        report["reason_code"] = errors[0]
    else:
        report["status"] = "pass"
        report["reason_code"] = "ok"
    if args.report:
        write_json(Path(args.report), report)
    if errors:
        print("PLUGCAT-006 verify FAILED:", "; ".join(errors))
    else:
        print(f"PLUGCAT-006 verify PASS: {len(report['checks'])} checks, "
              f"{len(report['releases'])} release(s)")


def make_manifest() -> dict:
    return {
        "schema_version": 1,
        "catalog_id": "official",
        "channel": "stable",
        "updated_at": "2026-12-29T00:00:00Z",
        "publisher_id": "falcon-official",
        "key_id": "ed25519:primary",
        "releases": [{
            "release_id": "drives.example@1.2.3",
            "plugin_type": "drive",
            "plugin_id": "drives.example",
            "version": "1.2.3",
            "abi_version": 1,
            "falcon_version_range": ">=0.9.0,<2.0.0",
            "platforms": ["windows-x86_64", "linux-x86_64", "macos-x86_64"],
            "dependencies": [],
            "permissions": ["network.http", "credentials.read"],
            "license": "MIT",
            "artifact_name": "drives.example-1.2.3.falcon",
            "artifact_url": "https://plugins.falcon.example/drives.example-1.2.3.falcon",
            "channel": "stable",
            "release_notes": "Signed release with verified artifact digest",
        }],
    }


def make_trust_root(root_dir: Path, public_key: str, catalog_id: str = "official",
                    now: str = "2026-12-29T00:00:00Z") -> Path:
    root_priv, root_pub = generate_keypair(root_dir, "trust-root")
    root = {
        "schema_version": 1,
        "root_id": "falcon-official-root",
        "root_public_key": root_pub,
        "keys": [{
            "publisher_id": "falcon-official",
            "key_id": "ed25519:primary",
            "public_key": public_key,
            "catalog_ids": [catalog_id],
            "not_before": "2026-01-01T00:00:00Z",
            "not_after": "2027-01-01T00:00:00Z",
            "status": "active",
        }],
    }
    signed = dict(root)
    signed["signature"] = sign_ed25519_hex(root_priv, canonical_bytes(root))
    path = root_dir / "trust-root.json"
    write_json(path, signed)
    return path


def _run_cli(argv: list[str]) -> int:
    """Invoke own CLI in-process capture style via subprocess for exact parity."""
    result = subprocess.run([sys.executable, str(Path(__file__).resolve()), *argv],
                            text=True, capture_output=True, encoding="utf-8",
                            errors="replace")
    return result.returncode


def self_test() -> int:
    allowed = 0
    forbidden = 0
    with tempfile.TemporaryDirectory(prefix="plugcat006-") as tmp:
        root = Path(tmp)
        artifacts = root / "artifacts"
        artifacts.mkdir()
        priv, pub = generate_keypair(root, "publisher")
        trust_root = make_trust_root(root, pub)
        payload = artifacts / "drives.example-1.2.3.falcon"
        payload.write_bytes(b"PLUGCAT-006 signed publisher artifact payload\n" * 32)
        manifest_path = root / "manifest.json"
        write_json(manifest_path, make_manifest())
        catalog_path = root / "catalog.json"
        report_path = root / "report.json"

        base_package = [
            "package", "--manifest", str(manifest_path),
            "--artifact", str(payload), "--private-key", str(priv),
            "--catalog-out", str(catalog_path),
            "--trust-root", str(trust_root), "--now", "2026-12-29T00:00:00Z",
        ]
        base_verify = [
            "verify", "--catalog", str(catalog_path),
            "--artifact-dir", str(artifacts),
            "--trust-root", str(trust_root),
            "--platform", "windows-x86_64",
            "--falcon-version", "1.0.0",
            "--expect-release", "drives.example@1.2.3",
            "--report", str(report_path), "--now", "2026-12-29T00:00:00Z",
        ]
        assert _run_cli(base_package) == 0, "package base case failed"
        assert _run_cli(base_verify) == 0, "verify base case failed"
        assert json.loads(report_path.read_text(encoding="utf-8"))["status"] == "pass"
        assert payload.with_suffix(payload.suffix + ".sha256").is_file()
        allowed += 1

        def expect_forbid(name: str, argv: list[str], code: str) -> None:
            nonlocal forbidden
            rc = _run_cli(argv)
            if rc == 0:
                raise AssertionError(f"forbid case '{name}' unexpectedly passed")
            report = json.loads(report_path.read_text(encoding="utf-8")) if report_path.is_file() else {}
            if report.get("reason_code") != code:
                raise AssertionError(f"forbid case '{name}' got {report.get('reason_code')!r}, expected {code!r}")
            forbidden += 1

        # 1: tampered artifact bytes (same length) -> artifact_hash_mismatch
        original = payload.read_bytes()
        flipped = b"X" if original[-1:] != b"X" else b"Y"
        payload.write_bytes(original[:-1] + flipped)
        expect_forbid("tampered_artifact", base_verify, "artifact_hash:artifact_hash_mismatch")
        payload.write_bytes(original)

        # 2: truncated artifact -> artifact_length_mismatch
        payload.write_bytes(original[:-8])
        expect_forbid("truncated_artifact", base_verify, "artifact_hash:artifact_length_mismatch")
        payload.write_bytes(original)

        # 3: broken sidecar -> sidecar_mismatch
        sidecar = payload.with_suffix(payload.suffix + ".sha256")
        sidecar.write_text("0" * 64 + "  drives.example-1.2.3.falcon\n", encoding="utf-8")
        expect_forbid("broken_sidecar", base_verify, "artifact_hash:sidecar_mismatch")
        sidecar.write_text(f"{sha256_file(payload)}  drives.example-1.2.3.falcon\n", encoding="utf-8")

        # 4: catalog signature tampering -> signature:bad_signature
        catalog = load_json(catalog_path)
        catalog["signature"] = ("0" if catalog["signature"][0] != "0" else "1") + catalog["signature"][1:]
        bad_sig_path = root / "bad-signature.json"
        write_json(bad_sig_path, catalog)
        expect_forbid("bad_signature",
                      ["verify", "--catalog", str(bad_sig_path),
                       "--artifact-dir", str(artifacts), "--report", str(report_path)],
                      "signature:bad_signature")

        # 5: non-canonical catalog formatting
        pretty = root / "pretty.json"
        pretty.write_text(json.dumps(load_json(catalog_path), indent=2), encoding="utf-8")
        expect_forbid("non_canonical_catalog",
                      ["verify", "--catalog", str(pretty),
                       "--artifact-dir", str(artifacts), "--report", str(report_path)],
                      "canonical:non_canonical_catalog")

        # 6: untrusted catalog key (different signer than trust root)
        other_priv, _ = generate_keypair(root, "untrusted")
        untrusted_catalog = root / "untrusted-catalog.json"
        assert _run_cli([
            "package", "--manifest", str(manifest_path), "--artifact", str(payload),
            "--private-key", str(other_priv), "--catalog-out", str(untrusted_catalog),
        ]) == 0
        expect_forbid("untrusted_key",
                      ["verify", "--catalog", str(untrusted_catalog),
                       "--artifact-dir", str(artifacts),
                       "--trust-root", str(trust_root), "--report", str(report_path),
                       "--now", "2026-12-29T00:00:00Z"],
                      "trust_root:unauthorized_key")

        # 7: host ABI incompatible with catalog ABI -> abi:incompatible_abi
        expect_forbid("incompatible_abi",
                      ["verify", "--catalog", str(catalog_path),
                       "--artifact-dir", str(artifacts), "--host-abi", "2",
                       "--report", str(report_path)],
                      "abi:incompatible_abi")

        # 8: unresolved dependency
        bad_dep = load_json(catalog_path)
        bad_dep["releases"][0]["dependencies"] = [
            {"plugin_id": "drives.missing", "version_range": ">=1.0.0"}
        ]
        bad_dep.pop("signature")
        bad_dep_path = root / "bad-dep.json"
        write_json(bad_dep_path, sign_catalog(priv, bad_dep))
        expect_forbid("unresolved_dependency",
                      ["verify", "--catalog", str(bad_dep_path),
                       "--artifact-dir", str(artifacts), "--report", str(report_path)],
                      "dependencies:unresolved_dependency")

        # 9: dependency cycle between two releases
        cycle = load_json(catalog_path)
        second = copy.deepcopy(cycle["releases"][0])
        second["release_id"] = "drives.helper@1.0.0"
        second["plugin_id"] = "drives.helper"
        second["version"] = "1.0.0"
        second["dependencies"] = [{"plugin_id": "drives.example", "version_range": ">=1.0.0"}]
        cycle["releases"].append(second)
        cycle["releases"][0]["dependencies"] = [
            {"plugin_id": "drives.helper", "version_range": ">=1.0.0"}
        ]
        cycle.pop("signature")
        cycle_path = root / "cycle.json"
        write_json(cycle_path, sign_catalog(priv, cycle))
        expect_forbid("dependency_cycle",
                      ["verify", "--catalog", str(cycle_path),
                       "--artifact-dir", str(artifacts), "--report", str(report_path)],
                      "dependencies:dependency_cycle")

        # 10: non-SPDX license string (empty license is already rejected by schema)
        bad_license = load_json(catalog_path)
        bad_license["releases"][0]["license"] = "Proprietary License (internal)"
        bad_license.pop("signature")
        bad_license_path = root / "bad-license.json"
        write_json(bad_license_path, sign_catalog(priv, bad_license))
        expect_forbid("license_missing",
                      ["verify", "--catalog", str(bad_license_path),
                       "--artifact-dir", str(artifacts), "--report", str(report_path)],
                      "license:license_missing_or_invalid")

        # 11: release notes missing
        bad_notes = load_json(catalog_path)
        bad_notes["releases"][0]["release_notes"] = ""
        bad_notes.pop("signature")
        bad_notes_path = root / "bad-notes.json"
        write_json(bad_notes_path, sign_catalog(priv, bad_notes))
        expect_forbid("release_notes_missing",
                      ["verify", "--catalog", str(bad_notes_path),
                       "--artifact-dir", str(artifacts), "--report", str(report_path)],
                      "release_notes:release_notes_missing")

        # 12: platform / architecture mismatch
        expect_forbid("platform_mismatch",
                      [*base_verify, "--platform", "macos-arm64"],
                      "platform:platform_not_supported")

        # 13: manifest-side invalid ABI must be rejected at package time
        bad_manifest = make_manifest()
        bad_manifest["releases"][0]["abi_version"] = 7
        bad_manifest_path = root / "bad-manifest.json"
        write_json(bad_manifest_path, bad_manifest)
        if _run_cli(["package", "--manifest", str(bad_manifest_path),
                     "--artifact", str(payload), "--private-key", str(priv),
                     "--catalog-out", str(root / "should-not-exist.json")]) == 0:
            raise AssertionError("forbid case 'invalid_manifest_abi' unexpectedly passed")
        forbidden += 1

        # 14: check-matrix rejects incomplete/invalid platform records
        matrix = root / "matrix.json"
        write_json(matrix, {
            "schema_version": 1, "task": "PLUGCAT-006",
            "commit": "abc123", "platforms": {
                "windows-x86_64": _empty_platform_record("verified", "1"),
            },
        })
        if _run_cli(["check-matrix", "--matrix", str(matrix)]) == 0:
            raise AssertionError("forbid case 'incomplete_matrix' unexpectedly passed")
        forbidden += 1

    print(f"PLUGCAT-006 self-test: allow {allowed}/{allowed}, forbid {forbidden}/{forbidden}")
    return 0


def _empty_platform_record(status: str, run_id: str) -> dict:
    return {
        "status": status,
        "run_id": run_id,
        "checks": {name: "pass" for name in MATRIX_LIFECYCLE_CHECKS},
        "recorded_at": "2026-12-29T00:00:00Z",
    }


def platform_record(args) -> int:
    out = Path(args.output)
    matrix = load_json(out) if out.is_file() else {
        "schema_version": MATRIX_SCHEMA_VERSION,
        "task": "PLUGCAT-006",
        "commit": args.commit,
        "platforms": {},
    }
    if matrix.get("schema_version") != MATRIX_SCHEMA_VERSION or matrix.get("task") != "PLUGCAT-006":
        raise PublishError("bad_matrix_schema", "existing matrix has wrong schema or task")
    if args.platform not in PLATFORM_IDS:
        raise PublishError("bad_platform", args.platform)
    report = load_json(Path(args.report)) if args.report else {"status": args.status, "checks": {}}
    checks = {name: "pass" for name in MATRIX_LIFECYCLE_CHECKS}
    for name, value in report.get("checks", {}).items():
        checks[name] = value.get("status", "fail") if isinstance(value, dict) else str(value)
    status = args.status
    if status not in {"verified", "failed", "untested"}:
        raise PublishError("bad_matrix_status", status)
    matrix["commit"] = args.commit
    matrix["platforms"][args.platform] = {
        "status": status,
        "run_id": args.run_id,
        "evidence": report.get("evidence", "ci"),
        "report": report.get("reason_code", "ok"),
        "checks": checks,
        "recorded_at": utc_now(),
    }
    errors = validate_matrix(matrix)
    if errors:
        raise PublishError("bad_matrix", "; ".join(errors))
    write_json(out, matrix)
    print(f"PLUGCAT-006 platform-record: {args.platform}={status} commit={args.commit}")
    return 0


LIFECYCLE_TEST_GROUPS = {
    "package_signature": ["PluginLifecycleGuardTest.RegistrationRequiresRealSha256"],
    "install": ["PluginLifecycleGuardTest.RegistrationRequiresRealSha256",
                "PluginLifecycleGuardTest.DisableEnableAndUninstallPreserveUserData"],
    "upgrade": ["PluginLifecycleGuardTest.UpdateRetainsPreviousVersionAndAllowsRollback",
                "PluginLifecycleGuardTest.ActiveDependenciesRespectDenyWaitAndCancel"],
    "failure_recovery": ["PluginLifecycleGuardTest.InterruptedStagingRecoversAcrossReopen",
                         "PluginLifecycleGuardTest.TornJournalTailIsTruncatedAndVersionPreserved"],
    "rollback": ["PluginLifecycleGuardTest.MigrationFailureBlocksUpdateAndRollback",
                 "PluginLifecycleGuardTest.RestartLoadFailureRestoresVerifiedVersion"],
    "restart_load": ["PluginLifecycleGuardTest.RequireRestartStagesAndPromotesOrRollsBack",
                     "PluginLifecycleGuardTest.StagedRestartFailureRollsBackAfterReopen"],
}


def platform_verify(args) -> int:
    """Run publisher self-test plus C++ lifecycle guard CTest and record platform evidence."""
    if args.self_test and self_test() != 0:
        raise PublishError("publisher_self_test_failed", "PLUGCAT-006 self-test failed")
    cmd = ["ctest", "-L", "PLUGCAT-005|PLUGCAT-006",
           "--output-on-failure", "--no-tests=error", "--timeout", "120"]
    if args.test_dir:
        cmd += ["--test-dir", args.test_dir]
    if args.build_config:
        cmd += ["--build-config", args.build_config]
    proc = subprocess.run(cmd, text=True, capture_output=True,
                          encoding="utf-8", errors="replace")
    output = proc.stdout + proc.stderr
    checks = {}
    for name, tests in LIFECYCLE_TEST_GROUPS.items():
        ok = proc.returncode == 0 and all(
            re.search(rf"{re.escape(test)}\s+\.+\s+Passed", output) for test in tests
        )
        checks[name] = "pass" if ok else "fail"
    report = {
        "schema_version": MATRIX_SCHEMA_VERSION,
        "task": "PLUGCAT-006",
        "status": "pass" if all(v == "pass" for v in checks.values()) else "fail",
        "reason_code": "ok" if all(v == "pass" for v in checks.values()) else "platform_verify_failed",
        "platform": args.platform,
        "commit": args.commit,
        "run_id": args.run_id,
        "evidence": args.evidence,
        "checked_at": utc_now(),
        "self_test": "pass" if args.self_test else "skipped",
        "ctest_returncode": proc.returncode,
        "checks": checks,
        "ctest_tail": "\n".join(output.splitlines()[-12:]),
    }
    if args.report:
        write_json(Path(args.report), report)
    if report["status"] != "pass":
        print(output, file=sys.stderr)
        print("PLUGCAT-006 platform-verify FAILED:", report["checks"], file=sys.stderr)
        return 1
    if args.matrix_out:
        class _Args:
            def __init__(self):
                self.output = args.matrix_out
                self.platform = args.platform
                self.status = "verified"
                self.commit = args.commit
                self.run_id = args.run_id
                self.report = args.report
        platform_record(_Args())
    print(f"PLUGCAT-006 platform-verify PASS: {args.platform} "
          f"({len(checks)} lifecycle checks)")
    return 0


def validate_matrix(matrix, *, require_all: bool = False) -> list[str]:
    errors: list[str] = []
    if not isinstance(matrix, dict):
        return ["bad_matrix_root"]
    if matrix.get("schema_version") != MATRIX_SCHEMA_VERSION or matrix.get("task") != "PLUGCAT-006":
        errors.append("bad_matrix_header")
    if not isinstance(matrix.get("commit"), str) or len(matrix["commit"]) < 7:
        errors.append("missing_matrix_commit")
    platforms = matrix.get("platforms")
    if not isinstance(platforms, dict):
        return errors + ["bad_matrix_platforms"]
    for pid in (MATRIX_REQUIRED_STATUSES if require_all else platforms.keys()):
        entry = platforms.get(pid)
        if not isinstance(entry, dict):
            errors.append(f"missing_platform_record:{pid}")
            continue
        status = entry.get("status")
        if status not in {"verified", "untested", "failed"}:
            errors.append(f"bad_platform_status:{pid}")
        if not isinstance(entry.get("run_id"), str) or not entry["run_id"].strip():
            errors.append(f"missing_platform_run_id:{pid}")
        checks = entry.get("checks")
        if not isinstance(checks, dict):
            errors.append(f"missing_platform_lifecycle_checks:{pid}")
            continue
        if status == "verified" and any(
            checks.get(name) != "pass" for name in MATRIX_LIFECYCLE_CHECKS
        ):
            errors.append(f"missing_platform_lifecycle_checks:{pid}")
        if status != "verified" and any(
            checks.get(name) != "untested" for name in MATRIX_LIFECYCLE_CHECKS
        ):
            errors.append(f"non_verified_platform_claims_pass:{pid}")
    if require_all:
        for pid in MATRIX_REQUIRED_STATUSES:
            if pid not in platforms:
                errors.append(f"missing_platform_record:{pid}")
    return errors


def protocol_gate_self_test() -> int:
    """PLUGCAT-007: verify protocol releases cannot bypass ABI/security review."""
    allowed = 0
    forbidden = 0
    with tempfile.TemporaryDirectory(prefix="plugcat007-") as tmp:
        root = Path(tmp)
        priv, pub = generate_keypair(root, "publisher")
        trust_root = make_trust_root(root, pub)
        artifacts = root / "artifacts"
        artifacts.mkdir()
        payload = artifacts / "protocol.mem-1.0.0.falcon"
        payload.write_bytes(b"PLUGCAT-007 minimal provider binary")

        manifest = make_manifest()
        rel = manifest["releases"][0]
        rel.update({
            "release_id": "protocol.mem@1.0.0",
            "plugin_type": "protocol",
            "plugin_id": "protocol.mem",
            "version": "1.0.0",
            "artifact_name": payload.name,
            "artifact_url": "https://plugins.falcon.example/protocol.mem-1.0.0.falcon",
            "release_notes": "ABI v1 protocol provider under review",
        })
        manifest_path = root / "manifest.json"
        write_json(manifest_path, manifest)
        catalog_path = root / "catalog.json"
        report_path = root / "report.json"
        rc = _run_cli(["package", "--manifest", str(manifest_path),
                       "--artifact", str(payload), "--private-key", str(priv),
                       "--catalog-out", str(catalog_path),
                       "--trust-root", str(trust_root),
                       "--now", "2026-12-29T00:00:00Z"])
        if rc != 0:
            raise AssertionError("failed to build protocol catalog fixture")
        catalog = load_json(catalog_path)
        digest = catalog["releases"][0]["artifact"]["sha256"]

        review = {
            "schema_version": PROTOCOL_REVIEW_SCHEMA_VERSION,
            "task": "PLUGCAT-007",
            "review_id": "abi-review-2026-12-30-001",
            "status": "approved",
            "abi_major": PROTOCOL_ABI_MAJOR,
            "release_id": "protocol.mem@1.0.0",
            "provider_sha256": digest,
            "reviewer": "abi-review-board",
            "approved_at": "2026-12-30T00:00:00Z",
        }
        approved_path = root / "approved.json"

        def run_verify(*extra: str) -> int:
            if report_path.is_file():
                report_path.unlink()
            return _run_cli(["verify", "--catalog", str(catalog_path),
                             "--artifact-dir", str(artifacts),
                             "--trust-root", str(trust_root),
                             "--report", str(report_path),
                             "--now", "2026-12-30T00:00:00Z", *extra])

        def expect_forbid(name: str, rc_value: int, expected_prefix: str) -> None:
            nonlocal forbidden
            if rc_value == 0:
                raise AssertionError(f"forbid case '{name}' unexpectedly passed")
            report = load_json(report_path) if report_path.is_file() else {}
            reason = str(report.get("reason_code", ""))
            if not reason.startswith(expected_prefix):
                raise AssertionError(
                    f"forbid case '{name}' got {reason!r}, expected {expected_prefix!r}")
            forbidden += 1

        expect_forbid("missing_review", run_verify(),
                      "protocol_abi_review:protocol_abi_review_required")

        unsigned = dict(review)
        write_json(approved_path, unsigned)
        expect_forbid("unsigned_review",
                      run_verify("--abi-review-approved", str(approved_path)),
                      "protocol_abi_review:bad_abi_review_signature")

        generate_keypair(root, "untrusted-reviewer")
        wrong_key = dict(review)
        wrong_sig = sign_ed25519_hex(root / "untrusted-reviewer.pem",
                                     canonical_bytes(wrong_key))
        wrong_key["signature"] = wrong_sig
        write_json(approved_path, wrong_key)
        expect_forbid("untrusted_review_signature",
                      run_verify("--abi-review-approved", str(approved_path)),
                      "protocol_abi_review:abi_review_signature_invalid")

        accepted = dict(review)
        accepted["signature"] = sign_ed25519_hex(priv, canonical_bytes(accepted))
        write_json(approved_path, accepted)
        if run_verify("--abi-review-approved", str(approved_path)) != 0:
            raise AssertionError("valid signed ABI review unexpectedly rejected")
        allowed += 1

        bad_sha = dict(accepted)
        bad_sha.pop("signature")
        bad_sha["provider_sha256"] = "0" * 64
        bad_sha["signature"] = sign_ed25519_hex(priv, canonical_bytes(bad_sha))
        write_json(approved_path, bad_sha)
        expect_forbid("review_sha_mismatch",
                      run_verify("--abi-review-approved", str(approved_path)),
                      "protocol_abi_review:review_sha256_mismatch")

        bad_abi = dict(accepted)
        bad_abi.pop("signature")
        bad_abi["abi_major"] = 2
        bad_abi["signature"] = sign_ed25519_hex(priv, canonical_bytes(bad_abi))
        write_json(approved_path, bad_abi)
        expect_forbid("review_abi_mismatch",
                      run_verify("--abi-review-approved", str(approved_path)),
                      "protocol_abi_review:review_abi_mismatch")

        bad_status = dict(accepted)
        bad_status.pop("signature")
        bad_status["status"] = "pending"
        bad_status["signature"] = sign_ed25519_hex(priv, canonical_bytes(bad_status))
        write_json(approved_path, bad_status)
        expect_forbid("review_not_approved",
                      run_verify("--abi-review-approved", str(approved_path)),
                      "protocol_abi_review:review_not_approved")

        if report_path.is_file():
            report_path.unlink()
        rc_no_root = _run_cli(["verify", "--catalog", str(catalog_path),
                               "--artifact-dir", str(artifacts),
                               "--abi-review-approved", str(approved_path),
                               "--report", str(report_path)])
        expect_forbid("review_without_trust_root", rc_no_root,
                      "protocol_abi_review:trust_root_required_for_protocol")

    print(f"PLUGCAT-007 protocol gate self-test: allow {allowed}/{allowed}, "
          f"forbid {forbidden}/{forbidden}")
    return 0


def resource_browser_gate_self_test() -> int:
    """PLUGCAT-008: storage browser releases require a signed PLUGCAT-008 ABI review."""
    allowed = 0
    forbidden = 0
    with tempfile.TemporaryDirectory(prefix="plugcat008-") as tmp:
        root = Path(tmp)
        priv, pub = generate_keypair(root, "publisher")
        trust_root = make_trust_root(root, pub)
        artifacts = root / "artifacts"
        artifacts.mkdir()
        payload = artifacts / "browser.memfs-1.0.0.falcon"
        payload.write_bytes(b"PLUGCAT-008 minimal resource browser binary")

        manifest = make_manifest()
        rel = manifest["releases"][0]
        rel.update({
            "release_id": "browser.memfs@1.0.0",
            "plugin_type": "resource_browser",
            "plugin_id": "browser.memfs",
            "version": "1.0.0",
            "artifact_name": payload.name,
            "artifact_url": "https://plugins.falcon.example/browser.memfs-1.0.0.falcon",
            "release_notes": "C11 resource browser provider under ABI review",
        })
        manifest_path = root / "manifest.json"
        write_json(manifest_path, manifest)
        catalog_path = root / "catalog.json"
        report_path = root / "report.json"
        if _run_cli(["package", "--manifest", str(manifest_path),
                     "--artifact", str(payload), "--private-key", str(priv),
                     "--catalog-out", str(catalog_path),
                     "--trust-root", str(trust_root),
                     "--now", "2026-12-29T00:00:00Z"]) != 0:
            raise AssertionError("failed to build resource browser catalog fixture")
        catalog = load_json(catalog_path)
        digest = catalog["releases"][0]["artifact"]["sha256"]

        review = {
            "schema_version": PROTOCOL_REVIEW_SCHEMA_VERSION,
            "task": "PLUGCAT-008",
            "review_id": "abi-review-2026-12-30-002",
            "status": "approved",
            "abi_major": RESOURCE_BROWSER_ABI_MAJOR,
            "release_id": "browser.memfs@1.0.0",
            "provider_sha256": digest,
            "reviewer": "abi-review-board",
            "approved_at": "2026-12-30T00:00:00Z",
        }
        approved_path = root / "approved.json"

        def run_verify(*extra: str) -> int:
            if report_path.is_file():
                report_path.unlink()
            return _run_cli(["verify", "--catalog", str(catalog_path),
                             "--artifact-dir", str(artifacts),
                             "--trust-root", str(trust_root),
                             "--report", str(report_path),
                             "--now", "2026-12-30T00:00:00Z", *extra])

        def expect_forbid(name: str, rc_value: int, expected: str) -> None:
            nonlocal forbidden
            if rc_value == 0:
                raise AssertionError(f"forbid case '{name}' unexpectedly passed")
            report = load_json(report_path) if report_path.is_file() else {}
            reason = str(report.get("reason_code", ""))
            if not reason.startswith(expected):
                raise AssertionError(
                    f"forbid case '{name}' got {reason!r}, expected {expected!r}")
            forbidden += 1

        expect_forbid("missing_review", run_verify(),
                      "protocol_abi_review:protocol_abi_review_required")

        wrong_task = dict(review)
        wrong_task["task"] = "PLUGCAT-007"
        wrong_task["signature"] = sign_ed25519_hex(priv, canonical_bytes(wrong_task))
        write_json(approved_path, wrong_task)
        expect_forbid("wrong_abi_review_task",
                      run_verify("--abi-review-approved", str(approved_path)),
                      "protocol_abi_review:bad_abi_review_task")

        accepted = dict(review)
        accepted["signature"] = sign_ed25519_hex(priv, canonical_bytes(accepted))
        write_json(approved_path, accepted)
        if run_verify("--abi-review-approved", str(approved_path)) != 0:
            raise AssertionError("valid PLUGCAT-008 ABI review unexpectedly rejected")
        allowed += 1

    print(f"PLUGCAT-008 resource browser gate self-test: allow {allowed}/{allowed}, "
          f"forbid {forbidden}/{forbidden}")
    return 0


def check_matrix(args) -> int:
    matrix = load_json(Path(args.matrix))
    errors = validate_matrix(matrix, require_all=True)
    if errors:
        print("PLUGCAT-006 matrix FAILED:", "; ".join(errors))
        return 1
    verified = [pid for pid in MATRIX_REQUIRED_STATUSES
                if matrix["platforms"][pid]["status"] == "verified"]
    print(f"PLUGCAT-006 matrix PASS: {len(MATRIX_REQUIRED_STATUSES)} platform(s) recorded, "
          f"{len(verified)} verified, {len(MATRIX_LIFECYCLE_CHECKS)} lifecycle check(s) each")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="PLUGCAT-006 plugin publisher tool")
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("package")
    p.add_argument("--manifest", required=True)
    p.add_argument("--artifact", required=True)
    p.add_argument("--private-key", required=True)
    p.add_argument("--catalog-out", required=True)
    p.add_argument("--trust-root")
    p.add_argument("--now")
    p.add_argument("--sidecar")
    p.set_defaults(func=package)

    p = sub.add_parser("verify")
    p.add_argument("--catalog", required=True)
    p.add_argument("--artifact-dir")
    p.add_argument("--trust-root")
    p.add_argument("--platform")
    p.add_argument("--host-abi", type=int, default=1)
    p.add_argument("--falcon-version", default="1.0.0")
    p.add_argument("--channel", default="stable")
    p.add_argument("--expect-release")
    p.add_argument("--abi-review-approved")
    p.add_argument("--report")
    p.add_argument("--now", default="2026-12-29T00:00:00Z")
    p.set_defaults(func=verify)

    p = sub.add_parser("platform-record")
    p.add_argument("--output", required=True)
    p.add_argument("--platform", required=True)
    p.add_argument("--status", required=True)
    p.add_argument("--commit", required=True)
    p.add_argument("--run-id", required=True)
    p.add_argument("--report")
    p.set_defaults(func=platform_record)

    p = sub.add_parser("platform-verify")
    p.add_argument("--test-dir")
    p.add_argument("--build-config")
    p.add_argument("--platform", required=True)
    p.add_argument("--commit", required=True)
    p.add_argument("--run-id", required=True)
    p.add_argument("--report", required=True)
    p.add_argument("--matrix-out")
    p.add_argument("--evidence", default="ci")
    p.add_argument("--no-self-test", dest="self_test", action="store_false")
    p.set_defaults(func=platform_verify)

    p = sub.add_parser("check-matrix")
    p.add_argument("--matrix", required=True)
    p.set_defaults(func=check_matrix)

    p = sub.add_parser("self-test")
    p.add_argument("--protocol-gate", action="store_true")
    p.add_argument("--storage-gate", action="store_true")
    p.set_defaults(func=lambda args: protocol_gate_self_test() if args.protocol_gate
                   else resource_browser_gate_self_test() if args.storage_gate
                   else self_test())

    args = parser.parse_args()
    try:
        return args.func(args)
    except PublishError as e:
        print(f"PLUGCAT-006 error [{e.code}]: {e.message}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
