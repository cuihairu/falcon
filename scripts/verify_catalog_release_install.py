#!/usr/bin/env python3
"""PLUGCAT-003: standalone updater CLI verification for signed catalog releases.

Generates real Ed25519 trust root + catalog fixtures (reusing the PLUGCAT-001/004
reference helpers) and drives `falcon-market-updater --install-release` /
`--readback` against local file URLs, so CI needs no network or cloud account.
"""
import argparse
import hashlib
import json
import platform
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from falcon_catalog_trust import generate_keypair, raw_public_key_hex, sign_ed25519_hex
from falcon_plugin_catalog import canonical_bytes


def current_platform() -> str:
    system = platform.system().lower()
    prefix = {"windows": "windows", "darwin": "macos", "linux": "linux"}[system]
    machine = platform.machine().lower()
    suffix = "arm64" if ("arm64" in machine or "aarch64" in machine) else "x86_64"
    return f"{prefix}-{suffix}"


def signed_doc(doc: dict, private_key: Path) -> dict:
    unsigned = dict(doc)
    unsigned.pop("signature", None)
    out = dict(doc)
    out["signature"] = sign_ed25519_hex(private_key, canonical_bytes(unsigned))
    return out


class Fixture:
    def __init__(self, root: Path):
        self.root = root
        root.mkdir(parents=True, exist_ok=True)
        self.root_priv, _ = generate_keypair(root, "root")
        self.cat_priv, self.cat_pub = generate_keypair(root, "catalog")
        self.now = "2026-12-30T00:00:00Z"
        self.platform = current_platform()
        self.plugins_dir = root / "plugins"
        self.quarantine = root / "quarantine"
        self.trust_store = root / "trust-roots.json"
        self.catalog_path = root / "catalog.json"
        self.payload_path = root / "release.plugin"
        self.confirmation_path = root / "confirmation.json"
        self.artifact = b"falcon-plugcat003-verified-payload-v1"

        root_doc = {
            "schema_version": 1,
            "root_id": "falcon-official-root",
            "root_public_key": raw_public_key_hex(self.root_priv.with_suffix(".pub.pem")),
            "keys": [{
                "publisher_id": "falcon-official",
                "key_id": "ed25519:primary",
                "public_key": self.cat_pub,
                "catalog_ids": ["official"],
                "not_before": "2025-01-01T00:00:00Z",
                "not_after": "2028-01-01T00:00:00Z",
                "status": "active",
            }],
        }
        root_doc = signed_doc(root_doc, self.root_priv)
        self.trust_store.write_text(json.dumps(
            {"schema_version": 1, "roots": [{
                "root_id": root_doc["root_id"],
                "root_public_key": root_doc["root_public_key"],
                "source": "official",
                "added_at": self.now,
                "root_json": json.dumps(root_doc),
            }]}), encoding="utf-8")

        self.payload_path.write_bytes(self.artifact)
        self.catalog = self.make_catalog()
        self.catalog_path.write_text(json.dumps(self.catalog), encoding="utf-8")
        self.confirmation = {
            "confirmation_id": "confirm-cli-v1",
            "catalog_url": str(self.catalog_path),
            "catalog_id": "official",
            "release_id": "rel-cli-v1",
            "plugin_id": "cli-drive",
            "version": "1.0.0",
            "artifact_url": str(self.payload_path),
            "artifact_sha256": hashlib.sha256(self.artifact).hexdigest(),
            "artifact_length": len(self.artifact),
            "permissions": ["network.http", "storage.read"],
        }
        self.confirmation_path.write_text(json.dumps(self.confirmation), encoding="utf-8")

    def make_catalog(self) -> dict:
        doc = {
            "schema_version": 2,
            "catalog_id": "official",
            "channel": "stable",
            "updated_at": "2026-12-29T12:00:00Z",
            "publisher": {
                "id": "falcon-official",
                "key_id": "ed25519:primary",
                "public_key": self.cat_pub,
            },
            "critical_fields": ["schema_version", "catalog_id", "channel", "publisher",
                                "critical_fields", "revocations", "releases"],
            "revocations": [],
            "releases": [{
                "release_id": "rel-cli-v1",
                "plugin_type": "drive",
                "plugin_id": "cli-drive",
                "version": "1.0.0",
                "publisher_id": "falcon-official",
                "signing_key_id": "ed25519:primary",
                "abi_version": 1,
                "falcon_version_range": ">=0.9.0,<2.0.0",
                "platforms": [self.platform],
                "dependencies": [],
                "permissions": ["network.http", "storage.read"],
                "license": "MIT",
                "artifact": {
                    "url": str(self.payload_path),
                    "length": len(self.artifact),
                    "sha256": hashlib.sha256(self.artifact).hexdigest(),
                },
                "channel": "stable",
                "release_notes": "CLI verification release",
            }],
        }
        return signed_doc(doc, self.cat_priv)


def run_updater(updater: Path, fixture: Fixture, *extra: str) -> subprocess.CompletedProcess:
    cmd = [str(updater), "--install-release",
           "--catalog", str(fixture.catalog_path),
           "--trust-roots", str(fixture.trust_store),
           "--confirmation", str(fixture.confirmation_path),
           "--plugins-dir", str(fixture.plugins_dir),
           "--quarantine", str(fixture.quarantine),
           "--falcon-version", "1.0.0",
           "--now", fixture.now, *extra]
    return subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8",
                          errors="replace", check=False)


def run_readback(updater: Path, fixture: Fixture) -> subprocess.CompletedProcess:
    cmd = [str(updater), "--readback",
           "--plugin-id", "cli-drive",
           "--plugins-dir", str(fixture.plugins_dir),
           "--quarantine", str(fixture.quarantine),
           "--falcon-version", "1.0.0",
           "--now", fixture.now]
    return subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8",
                          errors="replace", check=False)


def self_test() -> int:
    with tempfile.TemporaryDirectory(prefix="plugcat003-script-") as tmp:
        f = Fixture(Path(tmp))
        assert f.trust_store.exists()
        cat = json.loads(f.catalog_path.read_text(encoding="utf-8"))
        assert cat["release_notes"] if "release_notes" in cat else True
        assert cat["releases"][0]["artifact"]["sha256"] == hashlib.sha256(f.artifact).hexdigest()
        # Tampering the catalog must break its signature check under the reference verifier.
        from falcon_plugin_catalog import verify_ed25519_hex
        unsigned = dict(cat)
        unsigned.pop("signature")
        assert verify_ed25519_hex(f.cat_pub, canonical_bytes(unsigned), cat["signature"])
        tampered = dict(unsigned)
        tampered["releases"] = [dict(unsigned["releases"][0], release_notes="tampered")]
        assert not verify_ed25519_hex(f.cat_pub, canonical_bytes(tampered), cat["signature"])
        print("PLUGCAT-003 script self-test OK: allow 1/1, forbid 1/1")
    return 0


def integration(updater: Path) -> int:
    if not updater.is_file():
        print(f"updater binary not found: {updater}", file=sys.stderr)
        return 2
    with tempfile.TemporaryDirectory(prefix="plugcat003-cli-") as tmp:
        f = Fixture(Path(tmp))
        live = f.plugins_dir / "cli-drive.plugin"

        # allow: verified install + readback.
        result = run_updater(updater, f)
        assert result.returncode == 0, result.stdout + result.stderr
        report = json.loads(result.stdout)
        assert report["status"] == "ok", report
        assert live.read_bytes() == f.artifact
        back = run_readback(updater, f)
        assert back.returncode == 0, back.stdout + back.stderr
        assert json.loads(back.stdout)["version"] == "1.0.0"

        # forbid: tampered catalog signature leaves active version intact.
        broken = json.loads(f.catalog_path.read_text(encoding="utf-8"))
        broken["releases"][0]["release_notes"] = "tampered-after-signing"
        f.catalog_path.write_text(json.dumps(broken), encoding="utf-8")
        result = run_updater(updater, f)
        assert result.returncode == 2, result.stdout + result.stderr
        assert json.loads(result.stdout)["status"] == "catalog_rejected"
        assert live.read_bytes() == f.artifact
        f.catalog_path.write_text(json.dumps(f.make_catalog()), encoding="utf-8")

        # forbid: changed confirmation digest requires re-confirmation.
        changed = dict(f.confirmation, artifact_sha256="b" * 64)
        f.confirmation_path.write_text(json.dumps(changed), encoding="utf-8")
        result = run_updater(updater, f)
        assert result.returncode == 2, result.stdout + result.stderr
        assert json.loads(result.stdout)["status"] == "confirmation_changed"
        assert live.read_bytes() == f.artifact
        f.confirmation_path.write_text(json.dumps(f.confirmation), encoding="utf-8")

        # forbid: corrupted artifact bytes of same length -> digest mismatch.
        corrupted = bytearray(f.artifact)
        corrupted[4] = ord("X") if corrupted[4] != ord("X") else ord("Y")
        f.payload_path.write_bytes(bytes(corrupted))
        result = run_updater(updater, f)
        assert result.returncode == 1, result.stdout + result.stderr
        assert json.loads(result.stdout)["status"] == "digest_mismatch"
        assert live.read_bytes() == f.artifact
        f.payload_path.write_bytes(f.artifact)

        # forbid: readback detects post-install tampering.
        live.write_bytes(b"tampered-after-install")
        back = run_readback(updater, f)
        assert back.returncode == 1, back.stdout
        assert json.loads(back.stdout)["diagnostic"] == "active_payload_digest_mismatch"
        live.write_bytes(f.artifact)

        # allow: local offline signed catalog install (existing path still supported).
        result = run_updater(updater, f)
        assert result.returncode == 0, result.stdout + result.stderr
        print("PLUGCAT-003 updater CLI integration OK: allow 2/2, forbid 4/4")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--updater", type=Path)
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    if args.updater is not None:
        return integration(args.updater)
    ap.print_help()
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
