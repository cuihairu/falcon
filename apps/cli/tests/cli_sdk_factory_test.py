#!/usr/bin/env python3
"""DLC-106e: falcon-cli (using Falcon::download SDK factory) downloads exact bytes."""
import hashlib
import http.server
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading


def main() -> int:
    cli = Path(sys.argv[1]).resolve()
    size = 2 * 1024 * 1024 + 321
    pattern = bytes((i * 37 + 11) % 256 for i in range(65536))
    body = (pattern * (size // len(pattern) + 1))[:size]
    expected_sha = hashlib.sha256(body).hexdigest()

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_HEAD(self):
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("ETag", '"cli-106e-v1"')
            self.end_headers()

        def do_GET(self):
            rng = self.headers.get("Range")
            start = 0
            end = len(body) - 1
            status = 200
            if rng and rng.startswith("bytes="):
                spec = rng[6:]
                parts = spec.split("-")
                start = int(parts[0]) if parts[0] else 0
                if len(parts) > 1 and parts[1]:
                    end = min(end, int(parts[1]))
                status = 206
            chunk = body[start:end + 1]
            self.send_response(status)
            if status == 206:
                self.send_header("Content-Range", f"bytes {start}-{end}/{len(body)}")
            self.send_header("Content-Length", str(len(chunk)))
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("ETag", '"cli-106e-v1"')
            self.end_headers()
            self.wfile.write(chunk)

        def log_message(self, *args):
            pass

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    port = srv.server_address[1]
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()

    tmp = Path(tempfile.mkdtemp(prefix="falcon-cli-106e-"))
    try:
        cfg = tmp / "empty-config.json"
        cfg.write_text("{}", encoding="utf-8")
        out_dir = tmp / "downloads"
        out_dir.mkdir()
        env = dict(os.environ)
        env["HOME"] = str(tmp)
        env["USERPROFILE"] = str(tmp)
        url = f"http://127.0.0.1:{port}/payload.bin"
        cmd = [str(cli), "--config", str(cfg), "-d", str(out_dir), "-o", "payload.bin", url]
        res = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=60)
        out_file = out_dir / "payload.bin"
        if res.returncode != 0 or not out_file.is_file():
            print("CLI failed:", res.returncode, res.stdout[-1500:], res.stderr[-1500:], file=sys.stderr)
            return 1
        actual = out_file.read_bytes()
        actual_sha = hashlib.sha256(actual).hexdigest()
        if actual != body or actual_sha != expected_sha:
            print(f"Digest mismatch: expected {expected_sha}, got {actual_sha}", file=sys.stderr)
            return 1
        print(f"CLI SDK download OK sha256={actual_sha}")
        return 0
    finally:
        srv.shutdown()
        srv.server_close()
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
