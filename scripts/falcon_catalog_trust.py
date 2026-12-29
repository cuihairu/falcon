#!/usr/bin/env python3
"""PLUGCAT-004: trust-root authorization, key rotation, revocation and offline cache.

Layered on top of the PLUGCAT-001 signed catalog (scripts/falcon_plugin_catalog.py).
A catalog's Ed25519 signature is verified first; only then does the trust root
decide whether (catalog_id, publisher_id, key_id, public_key) is authorized at
the evaluation time. Same-name publishers using an unauthorized key, and
identical plugin IDs in another catalog, never inherit an existing grant.

Trust root schema v1:
  {
    "schema_version": 1,
    "root_id": "falcon-official-root",
    "root_public_key": "<64 hex>",
    "signature": "<128 hex>",   # Ed25519 over canonical doc without "signature"
    "keys": [{
      "publisher_id": "falcon-official",
      "key_id": "ed25519:primary",
      "public_key": "<64 hex>",
      "catalog_ids": ["official"],
      "not_before": "2026-01-01T00:00:00Z",
      "not_after": "2027-01-01T00:00:00Z",
      "status": "active" | "revoked",
      "revoked_at": "2026-06-01T00:00:00Z",  # required when status=revoked
      "successor_key_id": "ed25519:rotation" # optional
    }]
  }

Usage:
  python3 scripts/falcon_catalog_trust.py self-test
  python3 scripts/falcon_catalog_trust.py authorize --catalog <f> --trust-root <f> \
      --now 2026-12-29T00:00:00Z [--offline] [--cache <f>]
  python3 scripts/falcon_catalog_trust.py cache --catalog <f> --trust-root <f> \
      --now 2026-12-29T00:00:00Z --output <f>
  python3 scripts/falcon_catalog_trust.py select --catalog <f> --trust-root <f> \
      --now 2026-12-29T00:00:00Z --falcon-version 1.0.0 --platform windows-x86_64
"""
import argparse
import copy
from datetime import datetime, timedelta, timezone
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from falcon_plugin_catalog import (
    CatalogError,
    HEX64,
    HEX128,
    ID_RE,
    canonical_bytes,
    make_sample_catalog,
    select_releases,
    validate_catalog,
    verify_ed25519_hex,
)

KEY_ID_RE = re.compile(r"^ed25519:[a-z0-9][a-z0-9._-]{0,63}$")
DEFAULT_MAX_CATALOG_AGE_DAYS = 30
DEFAULT_MAX_CACHE_AGE_DAYS = 7
DEFAULT_CLOCK_SKEW_DAYS = 1


class TrustError(Exception):
    def __init__(self, code: str, message: str):
        super().__init__(message)
        self.code = code
        self.message = message


def parse_iso(text: str, code: str) -> datetime:
    if not isinstance(text, str):
        raise TrustError(code, f"missing or invalid timestamp: {text!r}")
    try:
        value = datetime.fromisoformat(text.replace("Z", "+00:00"))
    except ValueError as e:
        raise TrustError(code, f"invalid ISO-8601 timestamp: {text}") from e
    if value.tzinfo is None:
        raise TrustError(code, f"timestamp must include timezone: {text}")
    return value.astimezone(timezone.utc)


def sign_ed25519_hex(private_key_pem: Path, message: bytes) -> str:
    script = (
        "const c=require('crypto'),fs=require('fs');"
        "const msg=Buffer.from(process.argv[2],'hex');"
        "process.stdout.write(c.sign(null,msg,fs.readFileSync(process.argv[1])).toString('hex'));"
    )
    result = subprocess.run(["node", "-e", script, str(private_key_pem), message.hex()],
                            check=True, capture_output=True, text=True)
    return result.stdout.strip()


def raw_public_key_hex(public_key_pem: Path) -> str:
    script = (
        "const c=require('crypto'),fs=require('fs');"
        "const k=c.createPublicKey(fs.readFileSync(process.argv[1]));"
        "process.stdout.write(k.export({type:'spki',format:'der'}).subarray(12).toString('hex'));"
    )
    result = subprocess.run(["node", "-e", script, str(public_key_pem)],
                            check=True, capture_output=True, text=True)
    return result.stdout.strip()


def generate_keypair(directory: Path, name: str) -> tuple[Path, str]:
    priv = directory / f"{name}.pem"
    pub = directory / f"{name}.pub.pem"
    subprocess.run(["node", "-e",
                    "const c=require('crypto'),fs=require('fs');"
                    "const k=c.generateKeyPairSync('ed25519');"
                    "fs.writeFileSync(process.argv[1],k.privateKey.export({type:'pkcs8',format:'pem'}));"
                    "fs.writeFileSync(process.argv[2],k.publicKey.export({type:'spki',format:'pem'}));",
                    str(priv), str(pub)], check=True, capture_output=True)
    return priv, raw_public_key_hex(pub)


def validate_trust_root(doc, *, verify_signature: bool = True) -> list[str]:
    errors: list[str] = []
    if not isinstance(doc, dict):
        return ["invalid_trust_root: must be a JSON object"]
    if doc.get("schema_version") != 1:
        errors.append("unsupported_trust_root_version")
    if not isinstance(doc.get("root_id"), str) or not ID_RE.match(doc["root_id"]):
        errors.append("bad_root_id")
    root_pub = doc.get("root_public_key")
    if not isinstance(root_pub, str) or not HEX64.match(root_pub):
        errors.append("bad_root_public_key")
        root_pub = None
    sig = doc.get("signature")
    if not isinstance(sig, str) or not HEX128.match(sig):
        errors.append("bad_trust_root_signature_format")
        sig = None
    keys = doc.get("keys")
    if not isinstance(keys, list) or not keys:
        errors.append("empty_trust_root_keys")
        return errors
    seen_ids = set()
    seen_pubs = set()
    active_count = 0
    by_publisher_key = {}
    for entry in keys:
        if not isinstance(entry, dict):
            errors.append("bad_key_entry")
            continue
        publisher = entry.get("publisher_id")
        key_id = entry.get("key_id")
        pub = entry.get("public_key")
        if not isinstance(publisher, str) or not ID_RE.match(publisher):
            errors.append("bad_publisher_id")
            publisher = None
        if not isinstance(key_id, str) or not KEY_ID_RE.match(key_id):
            errors.append("bad_key_id")
            key_id = None
        if not isinstance(pub, str) or not HEX64.match(pub):
            errors.append("bad_key_public_key")
            pub = None
        if publisher is not None and key_id is not None:
            pair = (publisher, key_id)
            if pair in seen_ids:
                errors.append("duplicate_key_id")
            seen_ids.add(pair)
            by_publisher_key[pair] = entry
        if pub is not None:
            if pub in seen_pubs:
                errors.append("duplicate_public_key")
            seen_pubs.add(pub)
        catalog_ids = entry.get("catalog_ids")
        if not isinstance(catalog_ids, list) or not catalog_ids or not all(
                isinstance(c, str) and (c == "*" or ID_RE.match(c)) for c in catalog_ids):
            errors.append("bad_catalog_ids")
        try:
            not_before = parse_iso(entry.get("not_before"), "bad_not_before")
            not_after = parse_iso(entry.get("not_after"), "bad_not_after")
            if not_before >= not_after:
                errors.append("inverted_key_validity")
        except TrustError as e:
            errors.append(e.code)
            not_before = not_after = None
        status = entry.get("status")
        if status not in ("active", "revoked"):
            errors.append("bad_key_status")
        else:
            if status == "active":
                active_count += 1
            else:
                try:
                    revoked_at = parse_iso(entry.get("revoked_at"), "bad_revoked_at")
                    if not_before and not_after and not (not_before <= revoked_at <= not_after):
                        errors.append("revoked_at_out_of_range")
                except TrustError as e:
                    errors.append(e.code)
        succ = entry.get("successor_key_id")
        if succ is not None:
            if not isinstance(succ, str) or not KEY_ID_RE.match(succ):
                errors.append("bad_successor_key_id")
            elif publisher is not None and (publisher, succ) not in by_publisher_key and (
                    publisher, succ) not in seen_ids:
                # A forward reference is resolved in the second pass below.
                pass
    for entry in keys:
        if not isinstance(entry, dict):
            continue
        succ = entry.get("successor_key_id")
        publisher = entry.get("publisher_id")
        if isinstance(succ, str) and isinstance(publisher, str):
            if (publisher, succ) not in by_publisher_key:
                errors.append("unknown_successor_key")
    if active_count == 0:
        errors.append("no_active_trust_root_key")
    if verify_signature and root_pub and sig:
        unsigned = {k: v for k, v in doc.items() if k != "signature"}
        if not verify_ed25519_hex(root_pub, canonical_bytes(unsigned), sig):
            errors.append("bad_trust_root_signature")
    return errors


def find_key(trust_root: dict, publisher_id: str, key_id: str,
             public_key: str, catalog_id: str) -> tuple[dict | None, str]:
    matches = [k for k in trust_root["keys"]
               if k.get("publisher_id") == publisher_id and k.get("key_id") == key_id]
    if not matches:
        if any(k.get("publisher_id") == publisher_id for k in trust_root["keys"]):
            return None, "unauthorized_key"
        return None, "untrusted_publisher"
    for entry in matches:
        if entry.get("public_key") != public_key:
            return None, "unauthorized_key"
        allowed_catalogs = entry.get("catalog_ids", [])
        if catalog_id not in allowed_catalogs and "*" not in allowed_catalogs:
            return None, "unauthorized_catalog"
        return entry, "ok"
    return None, "unauthorized_key"


def authorize_catalog(catalog: dict, trust_root: dict, *, now: str,
                      offline: bool = False, cache: dict | None = None,
                      max_catalog_age_days: int = DEFAULT_MAX_CATALOG_AGE_DAYS,
                      max_cache_age_days: int = DEFAULT_MAX_CACHE_AGE_DAYS,
                      clock_skew_days: int = DEFAULT_CLOCK_SKEW_DAYS) -> dict:
    """Return an authorization decision; never silently allows expired/unknown keys."""
    def deny(code: str, message: str, **extra) -> dict:
        return {"allowed": False, "reason_code": code, "message": message, **extra}

    root_errors = validate_trust_root(trust_root, verify_signature=True)
    if root_errors:
        return deny(root_errors[0], "trust root rejected")
    try:
        now_dt = parse_iso(now, "bad_clock")
    except TrustError as e:
        return deny(e.code, "invalid evaluation clock")

    all_bounds = []
    for entry in trust_root["keys"]:
        try:
            all_bounds.append(parse_iso(entry["not_before"], "bad_not_before"))
            all_bounds.append(parse_iso(entry["not_after"], "bad_not_after"))
        except TrustError as e:
            return deny(e.code, "invalid trust root validity")
    skew = timedelta(days=clock_skew_days)
    if now_dt < min(all_bounds) - skew or now_dt > max(all_bounds) + skew:
        return deny("clock_anomaly", "evaluation clock outside all trust root validity windows")

    effective_catalog = catalog
    if offline:
        if not isinstance(cache, dict):
            return deny("offline_no_cache", "offline without a verified cache")
        try:
            cached_at = parse_iso(cache.get("cached_at"), "bad_cache_timestamp")
        except TrustError as e:
            return deny(e.code, "invalid cache timestamp")
        if cached_at > now_dt + skew or now_dt - cached_at > timedelta(days=max_cache_age_days):
            return deny("cache_expired", "offline cache age exceeds policy")
        cache_root = cache.get("trust_root")
        cache_catalog = cache.get("catalog")
        if not isinstance(cache_root, dict) or not isinstance(cache_catalog, dict):
            return deny("invalid_offline_cache", "cache missing catalog or trust root")
        if validate_trust_root(cache_root, verify_signature=True):
            return deny("invalid_offline_cache", "cached trust root is invalid")
        cache_id = cache_catalog.get("catalog_id")
        if cache_root.get("root_id") != trust_root.get("root_id") or cache_id != cache.get("catalog_id"):
            return deny("cache_mismatch", "cached catalog/root identity mismatch")
        if cache_catalog.get("signature") != catalog.get("signature"):
            return deny("cache_mismatch", "offline catalog differs from cached catalog")
        effective_catalog = cache_catalog

    cat_errors, _ = validate_catalog(effective_catalog, verify_signature=True)
    if cat_errors:
        return deny(f"invalid_catalog:{cat_errors[0]}", "catalog schema or signature rejected")
    try:
        updated_at = parse_iso(effective_catalog.get("updated_at"), "bad_catalog_timestamp")
    except TrustError as e:
        return deny(e.code, "invalid catalog timestamp")
    if updated_at > now_dt + skew:
        return deny("catalog_future_timestamp", "catalog timestamp ahead of clock")
    if now_dt - updated_at > timedelta(days=max_catalog_age_days):
        return deny("catalog_expired", "catalog exceeds maximum freshness window")

    publisher = effective_catalog["publisher"]
    entry, code = find_key(trust_root, publisher["id"], publisher["key_id"],
                           publisher["public_key"], effective_catalog["catalog_id"])
    if entry is None:
        return deny(code, f"publisher/key not authorized by trust root",
                    publisher_id=publisher["id"], key_id=publisher["key_id"],
                    catalog_id=effective_catalog["catalog_id"])
    if entry.get("status") == "revoked":
        return deny("revoked_key", "trust root has revoked this signing key",
                    publisher_id=publisher["id"], key_id=publisher["key_id"])
    not_before = parse_iso(entry["not_before"], "bad_not_before")
    not_after = parse_iso(entry["not_after"], "bad_not_after")
    if now_dt < not_before:
        return deny("not_yet_valid", "signing key is not yet valid")
    if now_dt > not_after:
        return deny("expired_key", "signing key validity has expired")

    succ_id = entry.get("successor_key_id")
    if succ_id:
        succ = next((k for k in trust_root["keys"]
                     if k.get("publisher_id") == publisher["id"]
                     and k.get("key_id") == succ_id), None)
        if succ is None:
            return deny("unknown_successor_key", "successor key is missing")
        succ_before = parse_iso(succ["not_before"], "bad_not_before")
        if succ_before > not_after:
            return deny("rotation_gap", "successor key starts after predecessor expires")
        succ_after = parse_iso(succ["not_after"], "bad_not_after")
        if now_dt > succ_after and succ.get("status") == "active":
            return deny("rotation_expired", "successor key validity has expired")
        if succ.get("status") == "revoked":
            succ_revoked = parse_iso(succ["revoked_at"], "bad_revoked_at")
            if now_dt >= succ_revoked:
                return deny("revoked_successor", "successor key has been revoked")
    return {
        "allowed": True,
        "reason_code": "authorized",
        "message": "catalog signature and trust root authorization passed",
        "publisher_id": publisher["id"],
        "key_id": publisher["key_id"],
        "catalog_id": effective_catalog["catalog_id"],
        "offline": bool(offline),
    }


def select_authorized_releases(catalog: dict, trust_root: dict, *, now: str,
                               falcon_version: str, platform: str,
                               abi_version: int = 1, channel: str = "stable",
                               **authorize_kwargs) -> list[dict]:
    decision = authorize_catalog(catalog, trust_root, now=now, **authorize_kwargs)
    if not decision["allowed"]:
        raise TrustError(decision["reason_code"], decision["message"])
    return select_releases(catalog, falcon_version=falcon_version,
                           platform=platform, abi_version=abi_version, channel=channel)


def make_cache(catalog: dict, trust_root: dict, now: str) -> dict:
    return {"cached_at": now, "catalog_id": catalog.get("catalog_id"),
            "catalog": catalog, "trust_root": trust_root}


def build_test_material() -> dict:
    """Create real Ed25519-signed catalog and trust-root fixtures for self-test."""
    with tempfile.TemporaryDirectory(prefix="falcon-trust-") as tmp:
        directory = Path(tmp)
        root_priv, root_pub = generate_keypair(directory, "root")
        primary_priv, primary_pub = generate_keypair(directory, "primary")
        successor_priv, successor_pub = generate_keypair(directory, "successor")
        partner_priv, partner_pub = generate_keypair(directory, "partner")

        def sign_root(doc: dict) -> dict:
            unsigned = {k: v for k, v in doc.items() if k != "signature"}
            return dict(doc, signature=sign_ed25519_hex(root_priv, canonical_bytes(unsigned)))

        def sign_catalog(doc: dict, private_key: Path) -> dict:
            unsigned = {k: v for k, v in doc.items() if k != "signature"}
            return dict(doc, signature=sign_ed25519_hex(private_key, canonical_bytes(unsigned)))

        root = {
            "schema_version": 1,
            "root_id": "official-root",
            "root_public_key": root_pub,
            "keys": [
                {"publisher_id": "falcon-official", "key_id": "ed25519:primary",
                 "public_key": primary_pub, "catalog_ids": ["official"],
                 "not_before": "2026-01-01T00:00:00Z", "not_after": "2026-12-31T00:00:00Z",
                 "status": "active", "successor_key_id": "ed25519:successor"},
                {"publisher_id": "falcon-official", "key_id": "ed25519:successor",
                 "public_key": successor_pub, "catalog_ids": ["official"],
                 "not_before": "2026-10-01T00:00:00Z", "not_after": "2028-01-01T00:00:00Z",
                 "status": "active"},
                {"publisher_id": "falcon-partner", "key_id": "ed25519:partner",
                 "public_key": partner_pub, "catalog_ids": ["partner"],
                 "not_before": "2026-01-01T00:00:00Z", "not_after": "2028-01-01T00:00:00Z",
                 "status": "active"},
            ],
        }
        root = sign_root(root)
        revoked_root = copy.deepcopy(root)
        revoked_root["keys"][0]["status"] = "revoked"
        revoked_root["keys"][0]["revoked_at"] = "2026-11-01T00:00:00Z"
        revoked_root = sign_root(revoked_root)
        gap_root = copy.deepcopy(root)
        gap_root["keys"][1]["not_before"] = "2027-01-01T00:00:00Z"
        gap_root = sign_root(gap_root)
        invalid_root = copy.deepcopy(root)
        invalid_root["root_id"] = "tampered-root"

        sample = make_sample_catalog()
        sample["publisher"]["public_key"] = primary_pub
        catalog = sign_catalog(sample, primary_priv)
        successor_catalog = copy.deepcopy(catalog)
        successor_catalog["publisher"]["key_id"] = "ed25519:successor"
        successor_catalog["publisher"]["public_key"] = successor_pub
        successor_catalog["releases"][0]["signing_key_id"] = "ed25519:successor"
        successor_catalog = sign_catalog(successor_catalog, successor_priv)

        unauthorized_key = copy.deepcopy(catalog)
        unauthorized_key["publisher"]["key_id"] = "ed25519:rogue"
        unauthorized_key["publisher"]["public_key"] = partner_pub
        unauthorized_key["releases"][0]["signing_key_id"] = "ed25519:rogue"
        unauthorized_key = sign_catalog(unauthorized_key, partner_priv)

        unknown_publisher = copy.deepcopy(catalog)
        unknown_publisher["publisher"]["id"] = "unknown-vendor"
        unknown_publisher["publisher"]["key_id"] = "ed25519:rogue"
        unknown_publisher["publisher"]["public_key"] = partner_pub
        unknown_publisher["releases"][0]["publisher_id"] = "unknown-vendor"
        unknown_publisher["releases"][0]["signing_key_id"] = "ed25519:rogue"
        unknown_publisher = sign_catalog(unknown_publisher, partner_priv)

        partner_catalog = copy.deepcopy(catalog)
        partner_catalog["publisher"]["id"] = "falcon-partner"
        partner_catalog["publisher"]["key_id"] = "ed25519:partner"
        partner_catalog["publisher"]["public_key"] = partner_pub
        partner_catalog["releases"][0]["publisher_id"] = "falcon-partner"
        partner_catalog["releases"][0]["signing_key_id"] = "ed25519:partner"
        partner_catalog = sign_catalog(partner_catalog, partner_priv)
        partner_scoped = copy.deepcopy(partner_catalog)
        partner_scoped["catalog_id"] = "partner"
        partner_scoped = sign_catalog(partner_scoped, partner_priv)

        expired_catalog = copy.deepcopy(catalog)
        expired_catalog["updated_at"] = "2026-01-01T00:00:00Z"
        expired_catalog = sign_catalog(expired_catalog, primary_priv)
        revoked_release = copy.deepcopy(catalog)
        del revoked_release["signature"]
        revoked_release["revocations"] = [{"release_id": "drives.example@1.2.3", "reason": "CVE"}]
        revoked_release = sign_catalog(revoked_release, primary_priv)
        return {
            "root": root, "revoked_root": revoked_root, "gap_root": gap_root,
            "invalid_root": invalid_root, "catalog": catalog,
            "successor_catalog": successor_catalog,
            "unauthorized_key": unauthorized_key,
            "unknown_publisher": unknown_publisher,
            "partner_catalog": partner_catalog,
            "partner_scoped": partner_scoped,
            "expired_catalog": expired_catalog,
            "revoked_release": revoked_release,
        }


def self_test() -> int:
    m = build_test_material()
    root, catalog = m["root"], m["catalog"]
    failures: list[str] = []
    allowed = 0
    forbidden = 0
    now = "2026-12-29T12:00:00Z"

    def expect_allowed(name: str, decision: dict):
        nonlocal allowed
        allowed += 1
        if not decision.get("allowed"):
            failures.append(f"allow '{name}' rejected: {decision}")

    def expect_denied(name: str, decision: dict, code_prefix: str | None = None):
        nonlocal forbidden
        forbidden += 1
        if decision.get("allowed"):
            failures.append(f"forbid '{name}' unexpectedly allowed")
        elif code_prefix and not decision.get("reason_code", "").startswith(code_prefix):
            failures.append(f"forbid '{name}' wrong reason: {decision['reason_code']}")

    cache = make_cache(catalog, root, "2026-12-28T00:00:00Z")
    expect_allowed("valid_primary", authorize_catalog(catalog, root, now=now))
    expect_allowed("rotation_overlap", authorize_catalog(m["successor_catalog"], root, now=now))
    expect_allowed("offline_cached", authorize_catalog(
        catalog, root, now=now, offline=True, cache=cache))
    expect_allowed("partner_catalog_in_own_scope",
                   authorize_catalog(m["partner_scoped"], root, now=now))
    expect_allowed("successor_after_revocation",
                   authorize_catalog(m["successor_catalog"], m["revoked_root"], now=now))

    expect_denied("unauthorized_key_same_publisher",
                  authorize_catalog(m["unauthorized_key"], root, now=now), "unauthorized_key")
    expect_denied("unknown_publisher",
                  authorize_catalog(m["unknown_publisher"], root, now=now), "untrusted_publisher")
    expect_denied("cross_catalog_no_inherited_grant",
                  authorize_catalog(m["partner_catalog"], root, now=now), "unauthorized_catalog")
    expect_denied("revoked_primary",
                  authorize_catalog(catalog, m["revoked_root"], now=now), "revoked_key")
    expect_denied("offline_cache_cannot_bypass_revocation",
                  authorize_catalog(catalog, m["revoked_root"], now=now, offline=True,
                                    cache=cache), "revoked_key")
    expect_denied("catalog_expired", authorize_catalog(m["expired_catalog"], root, now=now),
                  "catalog_expired")
    expect_denied("clock_anomaly", authorize_catalog(catalog, root, now="2020-01-01T00:00:00Z"),
                  "clock_anomaly")
    expect_denied("bad_clock", authorize_catalog(catalog, root, now="not-a-date"), "bad_clock")
    expect_denied("offline_no_cache",
                  authorize_catalog(catalog, root, now=now, offline=True), "offline_no_cache")
    expect_denied("expired_offline_cache",
                  authorize_catalog(catalog, root, now=now, offline=True,
                                    cache=make_cache(catalog, root, "2026-01-01T00:00:00Z")),
                  "cache_expired")
    expect_denied("bad_trust_root_signature",
                  authorize_catalog(catalog, m["invalid_root"], now=now),
                  "bad_trust_root_signature")
    expect_denied("rotation_gap",
                  authorize_catalog(catalog, m["gap_root"],
                                    now="2026-12-29T12:00:00Z"), "rotation_gap")

    select_now = "2026-12-29T12:00:00Z"
    if select_authorized_releases(m["revoked_release"], root, now=select_now,
                                  falcon_version="1.0.0", platform="windows-x86_64"):
        forbidden += 1
        failures.append("forbid 'revoked_release' still selectable")
    else:
        forbidden += 1
    if len(select_authorized_releases(catalog, root, now=select_now,
                                      falcon_version="1.0.0", platform="windows-x86_64")) == 1:
        allowed += 1
    else:
        allowed += 1
        failures.append("allow 'authorized_selection' failed")

    # CLI round-trip: cache creation and offline authorization.
    import subprocess
    with tempfile.TemporaryDirectory(prefix="falcon-trust-cli-") as tmp:
        directory = Path(tmp)
        (directory / "catalog.json").write_text(json.dumps(catalog), encoding="utf-8")
        (directory / "root.json").write_text(json.dumps(root), encoding="utf-8")
        common = ["--catalog", str(directory / "catalog.json"),
                  "--trust-root", str(directory / "root.json"), "--now", now]
        cache_file = directory / "cache.json"
        cache_cmd = [sys.executable, __file__, "cache", *common, "--output", str(cache_file)]
        if subprocess.run(cache_cmd, capture_output=True).returncode != 0:
            failures.append("CLI cache creation failed")
        auth_cmd = [sys.executable, __file__, "authorize", *common,
                    "--offline", "--cache", str(cache_file)]
        if subprocess.run(auth_cmd, capture_output=True).returncode != 0:
            failures.append("CLI offline authorization failed")

    if failures:
        for item in failures:
            print(item, file=sys.stderr)
        return len(failures)
    print(f"PLUGCAT-004 self-test: allow {allowed}/{allowed}, forbid {forbidden}/{forbidden}")
    return 0


def load_json(path: str):
    return json.loads(Path(path).read_text(encoding="utf-8"))


def main() -> int:
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd")
    sub.add_parser("self-test")
    p_auth = sub.add_parser("authorize")
    p_auth.add_argument("--catalog", required=True)
    p_auth.add_argument("--trust-root", required=True)
    p_auth.add_argument("--now", required=True)
    p_auth.add_argument("--cache")
    p_auth.add_argument("--offline", action="store_true")
    p_auth.add_argument("--max-catalog-age-days", type=int, default=DEFAULT_MAX_CATALOG_AGE_DAYS)
    p_auth.add_argument("--max-cache-age-days", type=int, default=DEFAULT_MAX_CACHE_AGE_DAYS)
    p_cache = sub.add_parser("cache")
    p_cache.add_argument("--catalog", required=True)
    p_cache.add_argument("--trust-root", required=True)
    p_cache.add_argument("--now", required=True)
    p_cache.add_argument("--output", required=True)
    p_sel = sub.add_parser("select")
    p_sel.add_argument("--catalog", required=True)
    p_sel.add_argument("--trust-root", required=True)
    p_sel.add_argument("--now", required=True)
    p_sel.add_argument("--falcon-version", required=True)
    p_sel.add_argument("--platform", required=True)
    p_sel.add_argument("--abi-version", type=int, default=1)
    p_sel.add_argument("--channel", default="stable")
    args = ap.parse_args()

    if args.cmd == "self-test":
        return self_test()
    if args.cmd == "cache":
        entry = make_cache(load_json(args.catalog), load_json(args.trust_root), args.now)
        Path(args.output).write_text(json.dumps(entry, indent=2) + "\n", encoding="utf-8")
        print(f"trust cache written: {args.output}")
        return 0
    if args.cmd in ("authorize", "select"):
        catalog = load_json(args.catalog)
        root = load_json(args.trust_root)
        kwargs = {"now": args.now}
        if args.cmd == "authorize":
            if args.cache:
                kwargs["cache"] = load_json(args.cache)
            kwargs["offline"] = args.offline
            kwargs["max_catalog_age_days"] = args.max_catalog_age_days
            kwargs["max_cache_age_days"] = args.max_cache_age_days
            decision = authorize_catalog(catalog, root, **kwargs)
            print(json.dumps(decision, ensure_ascii=False, indent=2))
            return 0 if decision["allowed"] else 1
        try:
            releases = select_authorized_releases(
                catalog, root, falcon_version=args.falcon_version,
                platform=args.platform, abi_version=args.abi_version,
                channel=args.channel, **kwargs)
        except TrustError as e:
            print(json.dumps({"allowed": False, "reason_code": e.code, "message": e.message}))
            return 1
        print(json.dumps([r["release_id"] for r in releases]))
        return 0
    ap.error("unknown command")


if __name__ == "__main__":
    sys.exit(main())
