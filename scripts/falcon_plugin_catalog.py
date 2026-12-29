#!/usr/bin/env python3
"""PLUGCAT-001: evolvable signed plugin catalog/release schema reference implementation.

Defines and validates a versioned catalog of signed plugin releases with:
  * plugin type, unique plugin/release ID, publisher and signing key ID
  * ABI version and Falcon semantic-version range, platform/architecture
  * dependencies, permissions, license, artifact URL/length/SHA-256
  * channel, revocation list and unknown critical field policy
  * canonical JSON encoding + Ed25519 signature verification (via Node crypto)

Usage:
  python3 scripts/falcon_plugin_catalog.py --self-test
  python3 scripts/falcon_plugin_catalog.py validate --catalog <file> [--verify-signature]
  python3 scripts/falcon_plugin_catalog.py canonical --catalog <file>
  python3 scripts/falcon_plugin_catalog.py select --catalog <file> \
      --falcon-version 0.9.0 --platform windows-x86_64 --abi-version 1

The schema contract is documented in docs/design/plugin-catalog-schema.zh.md.
"""
import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

SUPPORTED_SCHEMA_VERSION = 2
SUPPORTED_TYPES = {"drive", "protocol", "resource_browser", "ui"}
SUPPORTED_PLATFORMS = {
    "windows-x86_64", "windows-arm64", "linux-x86_64", "linux-arm64",
    "macos-x86_64", "macos-arm64",
}
SUPPORTED_CHANNELS = {"stable", "beta", "nightly"}
SUPPORTED_ABI_VERSIONS = {1}
KNOWN_PERMISSIONS = {
    "network.http", "network.lan", "storage.read", "storage.write",
    "credentials.read", "credentials.write", "clipboard.read", "daemon.rpc",
}
HEX64 = re.compile(r"^[0-9a-f]{64}$")
HEX128 = re.compile(r"^[0-9a-f]{128}$")
SEMVER = re.compile(r"^(\d+)\.(\d+)\.(\d+)$")
CONSTRAINT = re.compile(r"^(>=|<=|>|<|=)(\d+)\.(\d+)\.(\d+)$")
ID_RE = re.compile(r"^[a-z0-9][a-z0-9._-]{2,63}$")
MIN_BASE_FIELDS = ("schema_version", "catalog_id", "channel", "publisher",
                   "critical_fields", "revocations", "releases")
RELEASE_FIELDS = (
    "release_id", "plugin_type", "plugin_id", "version", "publisher_id",
    "signing_key_id", "abi_version", "falcon_version_range", "platforms",
    "dependencies", "permissions", "license", "artifact", "channel",
    "release_notes",
)


class CatalogError(Exception):
    def __init__(self, code: str, message: str):
        super().__init__(message)
        self.code = code
        self.message = message


def canonical_bytes(obj) -> bytes:
    """Deterministic UTF-8 JSON: keys sorted by UTF-8 bytes, compact separators."""
    def normalize(value):
        if isinstance(value, dict):
            return {k: normalize(value[k]) for k in sorted(value, key=lambda s: s.encode("utf-8"))}
        if isinstance(value, list):
            return [normalize(v) for v in value]
        if isinstance(value, float):
            raise CatalogError("non_canonical_number", "floating point numbers are not canonical")
        return value

    return json.dumps(normalize(obj), ensure_ascii=False, separators=(",", ":"),
                      allow_nan=False).encode("utf-8")


def parse_semver(text: str) -> tuple[int, int, int]:
    m = SEMVER.match(text)
    if not m:
        raise CatalogError("bad_semver", f"invalid semantic version: {text}")
    return tuple(int(x) for x in m.groups())


def version_satisfies(version: str, constraint: str) -> bool:
    v = parse_semver(version)
    for part in constraint.split(","):
        m = CONSTRAINT.match(part.strip())
        if not m:
            raise CatalogError("bad_version_range", f"invalid version constraint: {part}")
        op, *nums = m.groups()
        bound = tuple(int(x) for x in nums)
        ok = {
            ">=": v >= bound, "<=": v <= bound,
            ">": v > bound, "<": v < bound, "=": v == bound,
        }[op]
        if not ok:
            return False
    return True


def verify_ed25519_hex(public_key_hex: str, message: bytes, signature_hex: str) -> bool:
    script = (
        "const c=require('crypto');"
        "let data='';process.stdin.on('data',d=>data+=d);"
        "process.stdin.on('end',()=>{try{"
        "const msg=Buffer.from(JSON.parse(data).message,'hex');"
        "const pub=c.createPublicKey({key:Buffer.from(JSON.parse(data).pub,'hex'),"
        "format:'der',type:'spki'});"
        "process.stdout.write(c.verify(null,msg,pub,"
        "Buffer.from(JSON.parse(data).sig,'hex'))?'1':'0');"
        "}catch(e){process.stdout.write('0');}});"
    )
    # Node's Ed25519 raw 32-byte public key needs a DER SPKI wrapper.
    spki_prefix = bytes.fromhex("302a300506032b6570032100")
    payload = json.dumps({
        "message": message.hex(), "pub": (spki_prefix + bytes.fromhex(public_key_hex)).hex(),
        "sig": signature_hex,
    })
    result = subprocess.run(["node", "-e", script], input=payload, text=True,
                            capture_output=True, encoding="utf-8", errors="replace")
    return result.returncode == 0 and result.stdout.strip() == "1"


def validate_catalog(doc, *, verify_signature: bool = False,
                     allow_local_artifact: bool = False) -> tuple[list[str], list[str]]:
    """Return (errors, warnings) where errors are catalog-level reject codes."""
    errors: list[str] = []
    warnings: list[str] = []
    if not isinstance(doc, dict):
        return ["bad_root: catalog must be a JSON object"], warnings

    version = doc.get("schema_version")
    if version != SUPPORTED_SCHEMA_VERSION:
        errors.append(f"unsupported_schema_version: {version}")
        return errors, warnings

    critical = doc.get("critical_fields")
    if not isinstance(critical, list) or not all(isinstance(x, str) for x in critical):
        errors.append("bad_critical_fields: must be a string list")
        critical = []
    for field in MIN_BASE_FIELDS:
        if field not in critical:
            errors.append(f"missing_critical_field_declaration: {field}")
    known_base_keys = set(MIN_BASE_FIELDS) | {"signature", "updated_at"}
    for key in doc:
        if key not in known_base_keys and key in critical:
            errors.append(f"unknown_critical_field: {key}")
        elif key not in known_base_keys:
            warnings.append(f"ignored_extension_field: {key}")

    catalog_id = doc.get("catalog_id")
    if not isinstance(catalog_id, str) or not ID_RE.match(catalog_id):
        errors.append("bad_catalog_id")
    channel = doc.get("channel")
    if channel not in SUPPORTED_CHANNELS:
        errors.append(f"bad_channel: {channel}")

    publisher = doc.get("publisher")
    if not isinstance(publisher, dict):
        errors.append("bad_publisher")
        publisher = {}
    pub_id = publisher.get("id")
    pub_key = publisher.get("public_key")
    key_id = publisher.get("key_id")
    if not isinstance(pub_id, str) or not ID_RE.match(pub_id):
        errors.append("bad_publisher_id")
    if not isinstance(pub_key, str) or not HEX64.match(pub_key):
        errors.append("bad_public_key")
    if not isinstance(key_id, str) or not key_id.startswith("ed25519:"):
        errors.append("bad_key_id")

    releases = doc.get("releases")
    if not isinstance(releases, list):
        errors.append("bad_releases: must be a list")
        return errors, warnings
    release_ids: set[str] = set()
    plugin_versions: set[tuple[str, str]] = set()
    for idx, rel in enumerate(releases):
        tag = f"release[{idx}]"
        if not isinstance(rel, dict):
            errors.append(f"{tag}: bad_release_object")
            continue
        for field in RELEASE_FIELDS:
            if field not in rel:
                errors.append(f"{tag}: missing_field:{field}")
        for key in rel:
            if key not in RELEASE_FIELDS and key in critical:
                errors.append(f"{tag}: unknown_critical_field:{key}")
            elif key not in RELEASE_FIELDS:
                warnings.append(f"{tag}: ignored_extension_field:{key}")
        rid = rel.get("release_id")
        pid = rel.get("plugin_id")
        ver = rel.get("version")
        if not isinstance(rid, str) or not rid or rid in release_ids:
            errors.append(f"{tag}: duplicate_or_empty_release_id:{rid}")
        else:
            release_ids.add(rid)
        if not isinstance(pid, str) or not ID_RE.match(pid):
            errors.append(f"{tag}: bad_plugin_id:{pid}")
        if not isinstance(ver, str) or not SEMVER.match(ver):
            errors.append(f"{tag}: bad_version:{ver}")
        elif isinstance(pid, str):
            pair = (pid, ver)
            if pair in plugin_versions:
                errors.append(f"{tag}: duplicate_plugin_version:{pid}@{ver}")
            plugin_versions.add(pair)
        if rel.get("plugin_type") not in SUPPORTED_TYPES:
            errors.append(f"{tag}: bad_plugin_type:{rel.get('plugin_type')}")
        if rel.get("publisher_id") != pub_id:
            errors.append(f"{tag}: publisher_mismatch")
        if rel.get("signing_key_id") != key_id:
            errors.append(f"{tag}: signing_key_mismatch")
        abi = rel.get("abi_version")
        if abi not in SUPPORTED_ABI_VERSIONS:
            errors.append(f"{tag}: incompatible_abi:{abi}")
        try:
            version_satisfies(ver if isinstance(ver, str) else "0.0.0",
                              str(rel.get("falcon_version_range", "")))
        except CatalogError as e:
            errors.append(f"{tag}: {e.code}")
        platforms = rel.get("platforms")
        if (not isinstance(platforms, list) or not platforms
                or any(p not in SUPPORTED_PLATFORMS for p in platforms)):
            errors.append(f"{tag}: bad_platforms:{platforms}")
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
            errors.append(f"{tag}: unknown_critical_permission:{perms}")
        if not isinstance(rel.get("license"), str) or not rel["license"].strip():
            errors.append(f"{tag}: license_missing")
        if rel.get("channel") not in SUPPORTED_CHANNELS:
            errors.append(f"{tag}: bad_channel")
        if not isinstance(rel.get("release_notes"), str):
            errors.append(f"{tag}: bad_release_notes")
        artifact = rel.get("artifact")
        if not isinstance(artifact, dict):
            errors.append(f"{tag}: bad_artifact")
            continue
        url = artifact.get("url")
        if not isinstance(url, str) or not (
            url.startswith("https://") or (allow_local_artifact and url.startswith("file://"))):
            errors.append(f"{tag}: bad_artifact_url:{url}")
        length = artifact.get("length")
        if not isinstance(length, int) or isinstance(length, bool) or length <= 0:
            errors.append(f"{tag}: bad_artifact_length:{length}")
        digest = artifact.get("sha256")
        if not isinstance(digest, str) or not HEX64.match(digest):
            errors.append(f"{tag}: bad_artifact_sha256:{digest}")

    revocations = doc.get("revocations")
    if not isinstance(revocations, list):
        errors.append("bad_revocations")
    else:
        for rev in revocations:
            if not isinstance(rev, dict) or rev.get("release_id") not in release_ids:
                errors.append(f"unknown_revocation_target:{rev}")

    if verify_signature:
        sig = doc.get("signature")
        if not isinstance(sig, str) or not HEX128.match(sig):
            errors.append("bad_signature_format")
        elif not isinstance(pub_key, str) or not HEX64.match(pub_key):
            errors.append("bad_public_key")
        else:
            unsigned = {k: v for k, v in doc.items() if k != "signature"}
            if not verify_ed25519_hex(pub_key, canonical_bytes(unsigned), sig):
                errors.append("bad_signature")
    return errors, warnings


def select_releases(doc, *, falcon_version: str, platform: str,
                    abi_version: int = 1, channel: str = "stable") -> list[dict]:
    errors, _ = validate_catalog(doc)
    if errors:
        raise CatalogError("invalid_catalog", "; ".join(errors))
    revoked = {r.get("release_id") for r in doc.get("revocations", []) if isinstance(r, dict)}
    out = []
    for rel in doc["releases"]:
        if rel["release_id"] in revoked:
            continue
        if rel["channel"] != channel or platform not in rel["platforms"]:
            continue
        if rel["abi_version"] != abi_version:
            continue
        if not version_satisfies(falcon_version, rel["falcon_version_range"]):
            continue
        out.append(rel)
    return sorted(out, key=lambda r: parse_semver(r["version"]), reverse=True)


def make_sample_catalog() -> dict:
    pub = "a" * 64
    return {
        "schema_version": 2,
        "catalog_id": "official",
        "channel": "stable",
        "updated_at": "2026-12-29T00:00:00Z",
        "publisher": {"id": "falcon-official", "key_id": "ed25519:primary", "public_key": pub},
        "critical_fields": list(MIN_BASE_FIELDS),
        "revocations": [],
        "releases": [{
            "release_id": "drives.example@1.2.3",
            "plugin_type": "drive",
            "plugin_id": "drives.example",
            "version": "1.2.3",
            "publisher_id": "falcon-official",
            "signing_key_id": "ed25519:primary",
            "abi_version": 1,
            "falcon_version_range": ">=0.9.0,<2.0.0",
            "platforms": ["windows-x86_64", "linux-x86_64"],
            "dependencies": [],
            "permissions": ["network.http", "credentials.read"],
            "license": "MIT",
            "artifact": {"url": "https://example.com/drives.example-1.2.3.falcon",
                         "length": 4096, "sha256": "b" * 64},
            "channel": "stable",
            "release_notes": "Initial signed release",
        }],
    }


def self_test() -> int:
    import copy
    good = make_sample_catalog()
    errors, warnings = validate_catalog(good)
    if errors or warnings:
        print("PLUGCAT-001 selftest allow failed:", errors, warnings, file=sys.stderr)
        return 1
    # Canonical encoding must be key-order independent.
    shuffled = json.loads(json.dumps(good, sort_keys=False))
    swapped = {"releases": shuffled["releases"], "schema_version": shuffled["schema_version"],
               "catalog_id": shuffled["catalog_id"], "channel": shuffled["channel"],
               "publisher": shuffled["publisher"], "critical_fields": shuffled["critical_fields"],
               "revocations": shuffled["revocations"], "updated_at": shuffled["updated_at"]}
    if canonical_bytes(swapped) != canonical_bytes(good):
        print("PLUGCAT-001 selftest canonical encoding not deterministic", file=sys.stderr)
        return 1
    selected = select_releases(good, falcon_version="1.0.0", platform="windows-x86_64")
    if len(selected) != 1:
        print("PLUGCAT-001 selftest compatible selection failed", file=sys.stderr)
        return 1

    bad_cases = {
        "unsupported_schema_version": lambda d: d.update({"schema_version": 1}),
        "unknown_critical_field": lambda d: d.update({"critical_fields": d["critical_fields"] + ["magic"], "magic": 1}),
        "unknown_critical_permission": lambda d: d["releases"][0].update({"permissions": ["root.shell"]}),
        "duplicate_release_id": lambda d: d["releases"].append(copy.deepcopy(d["releases"][0])),
        "duplicate_plugin_version": lambda d: d["releases"].append(
            dict(copy.deepcopy(d["releases"][0]), release_id="drives.example@1.2.3-alt")),
        "bad_plugin_type": lambda d: d["releases"][0].update({"plugin_type": "kernel"}),
        "incompatible_abi": lambda d: d["releases"][0].update({"abi_version": 99}),
        "bad_version_range": lambda d: d["releases"][0].update({"falcon_version_range": "???@"}),
        "bad_platform": lambda d: d["releases"][0].update({"platforms": ["solaris-sparc"]}),
        "bad_artifact_url": lambda d: d["releases"][0]["artifact"].update({"url": "http://example.com/x"}),
        "bad_artifact_length": lambda d: d["releases"][0]["artifact"].update({"length": 0}),
        "bad_artifact_sha256": lambda d: d["releases"][0]["artifact"].update({"sha256": "short"}),
        "license_missing": lambda d: d["releases"][0].update({"license": ""}),
        "publisher_mismatch": lambda d: d["releases"][0].update({"publisher_id": "other"}),
        "unknown_revocation": lambda d: d.update({"revocations": [{"release_id": "missing"}]}),
        "bad_signature_format": lambda d: d.update({"signature": "zz"}),
    }
    errors = 0
    for name, mutate in bad_cases.items():
        candidate = copy.deepcopy(good)
        mutate(candidate)
        found, _ = validate_catalog(candidate, verify_signature=(name == "bad_signature_format"))
        if not found:
            print(f"PLUGCAT-001 selftest forbid '{name}' not detected", file=sys.stderr)
            errors += 1
    # Revoked releases are excluded from selection.
    revoked = copy.deepcopy(good)
    revoked["revocations"] = [{"release_id": "drives.example@1.2.3", "reason": "CVE"}]
    if select_releases(revoked, falcon_version="1.0.0", platform="windows-x86_64"):
        print("PLUGCAT-001 selftest forbid 'revoked_selected' not detected", file=sys.stderr)
        errors += 1
    # Real Ed25519 signature round-trip via Node crypto.
    with tempfile.TemporaryDirectory(prefix="falcon-catalog-") as tmp:
        priv = Path(tmp) / "priv.pem"
        pub = Path(tmp) / "pub.pem"
        subprocess.run(["node", "-e",
                        "const c=require('crypto'),fs=require('fs');"
                        "const k=c.generateKeyPairSync('ed25519');"
                        "fs.writeFileSync(process.argv[1],k.privateKey.export({type:'pkcs8',format:'pem'}));"
                        "fs.writeFileSync(process.argv[2],k.publicKey.export({type:'spki',format:'pem'}));",
                        str(priv), str(pub)], check=True, capture_output=True)
        raw_pub = subprocess.run(["node", "-e",
                                  "const c=require('crypto'),fs=require('fs');"
                                  "const k=c.createPublicKey(fs.readFileSync(process.argv[1]));"
                                  "process.stdout.write(k.export({type:'spki',format:'der'}).subarray(12).toString('hex'));",
                                  str(pub)], check=True, capture_output=True, text=True).stdout.strip()
        signed = copy.deepcopy(good)
        signed["publisher"]["public_key"] = raw_pub
        sig_hex = subprocess.run(["node", "-e",
                                  "const c=require('crypto'),fs=require('fs');"
                                  "const msg=Buffer.from(process.argv[2],'hex');"
                                  "process.stdout.write(c.sign(null,msg,fs.readFileSync(process.argv[1])).toString('hex'));",
                                  str(priv), canonical_bytes(signed).hex()],
                                 check=True, capture_output=True, text=True).stdout.strip()
        signed["signature"] = sig_hex
        found, _ = validate_catalog(signed, verify_signature=True)
        if found:
            print("PLUGCAT-001 selftest signature round-trip failed:", found, file=sys.stderr)
            errors += 1
        tampered = copy.deepcopy(signed)
        tampered["releases"][0]["artifact"]["length"] = 9999
        found, _ = validate_catalog(tampered, verify_signature=True)
        if not found:
            print("PLUGCAT-001 selftest forbid 'tampered_signature' not detected", file=sys.stderr)
            errors += 1
    total = len(bad_cases) + 3  # revoked + signature round-trip + tampered
    if not errors:
        print(f"PLUGCAT-001 self-test: allow 3/3, forbid {total}/{total}")
    return errors


def main() -> int:
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd")
    sub.add_parser("self-test")
    p_val = sub.add_parser("validate")
    p_val.add_argument("--catalog", type=Path, required=True)
    p_val.add_argument("--verify-signature", action="store_true")
    p_val.add_argument("--allow-local-artifact", action="store_true")
    p_can = sub.add_parser("canonical")
    p_can.add_argument("--catalog", type=Path, required=True)
    p_sel = sub.add_parser("select")
    p_sel.add_argument("--catalog", type=Path, required=True)
    p_sel.add_argument("--falcon-version", required=True)
    p_sel.add_argument("--platform", required=True)
    p_sel.add_argument("--abi-version", type=int, default=1)
    p_sel.add_argument("--channel", default="stable")
    args = ap.parse_args()
    cmd = args.cmd or "self-test"
    if cmd == "self-test":
        return 1 if self_test() else 0
    doc = json.loads(args.catalog.read_text(encoding="utf-8"))
    if cmd == "canonical":
        sys.stdout.buffer.write(canonical_bytes(doc))
        return 0
    if cmd == "validate":
        errors, warnings = validate_catalog(doc, verify_signature=args.verify_signature,
                                           allow_local_artifact=args.allow_local_artifact)
        for w in warnings:
            print("warning:", w)
        for e in errors:
            print("error:", e, file=sys.stderr)
        if not errors:
            print("PLUGCAT-001 catalog valid")
        return 1 if errors else 0
    if cmd == "select":
        try:
            releases = select_releases(doc, falcon_version=args.falcon_version,
                                       platform=args.platform, abi_version=args.abi_version,
                                       channel=args.channel)
        except CatalogError as e:
            print("PLUGCAT-001:", e, file=sys.stderr)
            return 1
        for rel in releases:
            print(rel["release_id"], rel["artifact"]["sha256"])
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
