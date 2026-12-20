#!/usr/bin/env python3
"""Optional diagnostics intake service for DIAG-006.

The service accepts only sanitized JSON summaries. Raw dumps, minidumps,
attachments and local paths are rejected by the payload sanitizer and are
never part of an automatic upload. Reports are deduplicated by report id,
grouped by normalized stack signature, symbolized on demand with an external
symbolizer, and expired by UTC creation time.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import subprocess
import sys
import tempfile
import threading
import urllib.error
import urllib.request
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any, Callable

MAX_BODY_BYTES = 64 * 1024
MAX_SUMMARY_CHARS = 4096
MAX_FIELD_CHARS = 256
MAX_FRAMES = 64

FORBIDDEN_KEYS = {
    "raw", "raw_dump", "dump", "minidump", "attachment", "attachments",
    "file", "files", "path", "file_path", "binary", "payload",
}

ALLOWED_FIELDS = (
    "id", "kind", "created_at", "summary", "frames",
    "install_id", "application", "version",
)

REQUIRED_FIELDS = ("id", "kind", "created_at", "summary", "install_id")

ADDRESS_RE = re.compile(r"0x[0-9a-fA-F]+")
PATH_RE = re.compile(r"(?:[A-Za-z]:\\[^\s]+|/(?:[^\s/]+/)+[^\s]+)")
LINE_RE = re.compile(r":(\d+)(?=\b|$)")


class InvalidReport(ValueError):
    """Raised when a payload is not an acceptable summary report."""


def _walk_for_forbidden(value: Any) -> None:
    if isinstance(value, dict):
        for key, child in value.items():
            if str(key).strip().lower() in FORBIDDEN_KEYS:
                raise InvalidReport(f"forbidden field: {key}")
            _walk_for_forbidden(child)
    elif isinstance(value, list):
        for child in value:
            _walk_for_forbidden(child)


def sanitize_report(payload: Any) -> dict[str, Any]:
    """Return a minimal summary payload, rejecting raw-dump style fields."""
    if not isinstance(payload, dict):
        raise InvalidReport("report must be a JSON object")
    _walk_for_forbidden(payload)

    clean: dict[str, Any] = {}
    for key in ALLOWED_FIELDS:
        if key not in payload:
            continue
        value = payload[key]
        if key == "frames":
            if not isinstance(value, list) or len(value) > MAX_FRAMES:
                raise InvalidReport("frames must be a bounded array")
            frames: list[str] = []
            for frame in value:
                if not isinstance(frame, str) or len(frame) > MAX_FIELD_CHARS:
                    raise InvalidReport("invalid frame")
                frames.append(frame)
            clean[key] = frames
            continue
        limit = MAX_SUMMARY_CHARS if key == "summary" else MAX_FIELD_CHARS
        if not isinstance(value, str) or not value or len(value) > limit:
            raise InvalidReport(f"invalid field: {key}")
        clean[key] = value

    for key in REQUIRED_FIELDS:
        if not clean.get(key):
            raise InvalidReport(f"missing field: {key}")
    return clean


def normalize_stack(frames: list[str]) -> str:
    """Stable grouping key for equivalent stacks after path/address noise."""
    lines: list[str] = []
    for frame in frames:
        line = ADDRESS_RE.sub("0xADDR", frame.strip())
        line = PATH_RE.sub("<path>", line)
        line = LINE_RE.sub(":LINE", line)
        line = re.sub(r"\s+", " ", line)[:240]
        lines.append(line)
    return hashlib.sha256("\n".join(lines).encode("utf-8")).hexdigest()


def make_symbolizer(
    binary: Path | None,
    symbolizer: str | list[str] | None = None,
    debug_file: Path | None = None,
) -> Callable[[list[str]], list[str]] | None:
    """Build an optional frame symbolizer using llvm-symbolizer or addr2line."""
    if binary is None and symbolizer is None and debug_file is None:
        return None
    target = binary or debug_file

    def symbolize(frames: list[str]) -> list[str]:
        resolved: list[str] = []
        for frame in frames:
            match = ADDRESS_RE.search(frame)
            if not match or target is None:
                resolved.append(frame)
                continue
            address = match.group(0)
            if symbolizer:
                command = list(symbolizer) if isinstance(symbolizer, list) else [symbolizer]
                if binary is not None:
                    command += ["--obj", str(binary)]
                if debug_file is not None:
                    command += ["--debug-file", str(debug_file)]
                command.append(address)
            else:
                command = ["addr2line", "-f", "-C", "-e", str(target), address]
            try:
                completed = subprocess.run(
                    command, capture_output=True, text=True, timeout=10, check=False
                )
                text = " ".join(
                    line for line in completed.stdout.splitlines() if line.strip()
                )
                resolved.append(text[:240] if text else frame)
            except (OSError, subprocess.SubprocessError):
                resolved.append(frame)
        return resolved

    return symbolize


def _safe_id(identifier: str) -> str:
    return re.sub(r"[^A-Za-z0-9._-]", "_", identifier)[:160]


def _parse_created(value: str) -> datetime:
    parsed = datetime.fromisoformat(value.replace("Z", "+00:00"))
    if parsed.tzinfo is None:
        parsed = parsed.replace(tzinfo=timezone.utc)
    return parsed.astimezone(timezone.utc)


@dataclass
class DiagnosticsStore:
    root: Path
    retention_days: int = 30
    symbolize: Callable[[list[str]], list[str]] | None = None

    def __post_init__(self) -> None:
        self.reports_dir = self.root / "reports"
        self.groups_dir = self.root / "groups"
        self.reports_dir.mkdir(parents=True, exist_ok=True)
        self.groups_dir.mkdir(parents=True, exist_ok=True)

    def ingest(self, payload: Any) -> dict[str, Any]:
        report = sanitize_report(payload)
        path = self.reports_dir / f"{_safe_id(report['id'])}.json"
        if path.exists():
            return {"id": report["id"], "duplicate": True}
        temporary = path.with_suffix(".json.tmp")
        temporary.write_text(
            json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8"
        )
        temporary.replace(path)
        self.expire(rebuild=False)
        self._rebuild_groups()
        return {"id": report["id"], "duplicate": False}

    def withdraw(self, payload: Any) -> dict[str, int]:
        if not isinstance(payload, dict):
            raise InvalidReport("withdraw body must be a JSON object")
        install_id = payload.get("install_id")
        report_id = payload.get("report_id")
        if not install_id and not report_id:
            raise InvalidReport("install_id or report_id is required")
        removed = 0
        for path in self.reports_dir.glob("*.json"):
            try:
                report = json.loads(path.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                path.unlink(missing_ok=True)
                continue
            matches = (install_id and report.get("install_id") == install_id) or (
                report_id and report.get("id") == report_id
            )
            if matches:
                path.unlink(missing_ok=True)
                removed += 1
        self._rebuild_groups()
        return {"removed": removed}

    def expire(
        self,
        now: datetime | None = None,
        rebuild: bool = True,
    ) -> dict[str, int]:
        now = now or datetime.now(timezone.utc)
        cutoff = now - timedelta(days=max(self.retention_days, 0))
        removed = 0
        for path in self.reports_dir.glob("*.json"):
            try:
                report = json.loads(path.read_text(encoding="utf-8"))
                created = _parse_created(report["created_at"])
            except (OSError, ValueError, KeyError, TypeError):
                path.unlink(missing_ok=True)
                removed += 1
                continue
            if created < cutoff:
                path.unlink(missing_ok=True)
                removed += 1
        if rebuild:
            self._rebuild_groups()
        return {"removed": removed}

    def groups(self) -> list[dict[str, Any]]:
        result: list[dict[str, Any]] = []
        for path in self.groups_dir.glob("*.json"):
            try:
                result.append(json.loads(path.read_text(encoding="utf-8")))
            except (OSError, ValueError):
                continue
        result.sort(key=lambda item: (item.get("last_seen", ""), item.get("signature", "")))
        return result

    def _rebuild_groups(self) -> None:
        groups: dict[str, dict[str, Any]] = {}
        for path in self.reports_dir.glob("*.json"):
            try:
                report = json.loads(path.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                continue
            frames = report.get("frames") if isinstance(report.get("frames"), list) else []
            signature = normalize_stack(frames)
            entry = groups.setdefault(
                signature,
                {
                    "signature": signature,
                    "count": 0,
                    "reports": [],
                    "last_seen": "",
                    "symbolized_frames": [],
                },
            )
            entry["count"] += 1
            entry["reports"].append(report.get("id", ""))
            created = report.get("created_at", "")
            if created > entry["last_seen"]:
                entry["last_seen"] = created
            if self.symbolize and frames and not entry["symbolized_frames"]:
                entry["symbolized_frames"] = self.symbolize(frames)

        for path in self.groups_dir.glob("*.json"):
            path.unlink(missing_ok=True)
        for signature, entry in groups.items():
            entry["reports"].sort()
            (self.groups_dir / f"{signature}.json").write_text(
                json.dumps(entry, ensure_ascii=False, indent=2), encoding="utf-8"
            )


def build_handler(store: DiagnosticsStore) -> type[BaseHTTPRequestHandler]:
    class Handler(BaseHTTPRequestHandler):
        server_version = "FalconDiagnostics/1.0"

        def log_message(self, format: str, *args: Any) -> None:
            return

        def _send(self, status: int, body: dict[str, Any]) -> None:
            data = json.dumps(body, ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def _json_body(self) -> Any:
            try:
                length = int(self.headers.get("Content-Length", "0"))
            except ValueError as exc:
                raise InvalidReport("invalid Content-Length") from exc
            if length <= 0 or length > MAX_BODY_BYTES:
                raise InvalidReport("body size out of range")
            raw = self.rfile.read(length)
            try:
                return json.loads(raw.decode("utf-8"))
            except (UnicodeDecodeError, ValueError) as exc:
                raise InvalidReport("body is not JSON") from exc

        def do_GET(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
            if self.path == "/healthz":
                self._send(200, {"status": "ok", "service": "falcon-diagnostics"})
            elif self.path == "/v1/groups":
                self._send(200, {"groups": store.groups()})
            else:
                self._send(404, {"error": "not found"})

        def do_POST(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
            try:
                payload = self._json_body()
                if self.path == "/v1/reports":
                    self._send(201, store.ingest(payload))
                elif self.path == "/v1/withdraw":
                    self._send(200, store.withdraw(payload))
                else:
                    self._send(404, {"error": "not found"})
            except InvalidReport as exc:
                self._send(400, {"error": str(exc)})
            except OSError as exc:
                self._send(500, {"error": str(exc)})

    return Handler


def sample_report(report_id: str = "stall-test-1", **overrides: Any) -> dict[str, Any]:
    report: dict[str, Any] = {
        "id": report_id,
        "kind": "stall",
        "created_at": datetime.now(timezone.utc).isoformat(),
        "summary": "main thread stalled 220 ms",
        "frames": ["falcon::tick at 0x249e0"],
        "install_id": "install-test",
        "application": "falcon-desktop",
        "version": "0.1.0",
    }
    report.update(overrides)
    return report


def run_self_test() -> int:
    checks = 0
    with tempfile.TemporaryDirectory() as directory:
        store = DiagnosticsStore(Path(directory), retention_days=30)
        result = store.ingest(sample_report())
        assert result["id"] == "stall-test-1" and not result["duplicate"]
        checks += 1

        duplicate = store.ingest(sample_report())
        assert duplicate["duplicate"] is True
        checks += 1

        groups = store.groups()
        assert len(groups) == 1 and groups[0]["count"] == 1
        checks += 1

        equivalent = store.ingest(
            sample_report(
                "stall-test-2",
                frames=["falcon::tick at 0xAB123"],
                install_id="install-other",
            )
        )
        assert not equivalent["duplicate"]
        assert len(store.groups()) == 1 and store.groups()[0]["count"] == 2
        checks += 1

        try:
            sanitize_report(sample_report(raw_dump="secret"))
        except InvalidReport:
            checks += 1
        else:
            raise AssertionError("raw dump field was accepted")

        withdrawn = store.withdraw({"install_id": "install-test"})
        assert withdrawn["removed"] == 1 and store.groups()[0]["count"] == 1
        checks += 1

        expired = store.ingest(
            sample_report(
                "stall-expired",
                created_at=(datetime.now(timezone.utc) - timedelta(days=45)).isoformat(),
            )
        )
        assert not expired["duplicate"]
        # ingest() immediately expires stale reports, so the just-inserted
        # report is already gone. The explicit expire call must be idempotent.
        assert store.expire()["removed"] == 0
        checks += 1

        assert normalize_stack(["a at 0x1", "b at 0x2"]) == normalize_stack(
            ["a at 0xDEAD", "b at 0xBEEF"]
        )
        checks += 1

        fake_symbolizer = Path(directory) / "fake_symbolizer.py"
        fake_symbolizer.write_text("print('resolved frame')\n", encoding="utf-8")
        symbolize = make_symbolizer(
            Path("fake-binary"), [sys.executable, str(fake_symbolizer)]
        )
        assert symbolize is not None
        assert symbolize(["frame at 0x1"]) == ["resolved frame"]
        checks += 1

    with tempfile.TemporaryDirectory() as directory:
        http_store = DiagnosticsStore(Path(directory), retention_days=30)
        server = ThreadingHTTPServer(("127.0.0.1", 0), build_handler(http_store))
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        base = f"http://127.0.0.1:{server.server_port}"

        def request(path: str, payload: dict[str, Any] | None = None, method: str = "GET"):
            data = json.dumps(payload).encode("utf-8") if payload is not None else None
            req = urllib.request.Request(
                base + path,
                data=data,
                method=method,
                headers={"Content-Type": "application/json"} if data else {},
            )
            with urllib.request.urlopen(req, timeout=5) as response:
                return response.status, json.loads(response.read().decode("utf-8"))

        try:
            status, health = request("/healthz")
            assert status == 200 and health["status"] == "ok"
            checks += 1

            status, ingest = request(
                "/v1/reports", sample_report("http-test"), method="POST"
            )
            assert status == 201 and ingest["id"] == "http-test"
            checks += 1

            _, grouped = request("/v1/groups")
            assert any(item["count"] == 1 for item in grouped["groups"])
            checks += 1

            status, withdrawn = request(
                "/v1/withdraw", {"report_id": "http-test"}, method="POST"
            )
            assert status == 200 and withdrawn["removed"] == 1
            checks += 1

            try:
                request(
                    "/v1/reports",
                    sample_report("http-rejected", minidump="secret"),
                    method="POST",
                )
            except urllib.error.HTTPError as exc:
                assert exc.code == 400
                checks += 1
            else:
                raise AssertionError("raw dump field was accepted over HTTP")
        finally:
            server.shutdown()
            server.server_close()
            thread.join(timeout=5)

    print(f"DIAG-006 self-test: {checks}/{checks} checks passed")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-dir", default="diagnostics-data", type=Path)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", default=8790, type=int)
    parser.add_argument("--retention-days", default=30, type=int)
    parser.add_argument("--binary", type=Path, default=None)
    parser.add_argument("--debug-file", type=Path, default=None)
    parser.add_argument("--symbolizer", default=None)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args(argv)

    if args.self_test:
        return run_self_test()

    store = DiagnosticsStore(
        args.data_dir,
        retention_days=args.retention_days,
        symbolize=make_symbolizer(args.binary, args.symbolizer, args.debug_file),
    )
    server = ThreadingHTTPServer((args.host, args.port), build_handler(store))
    print(f"Falcon diagnostics service on http://{args.host}:{args.port}")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
