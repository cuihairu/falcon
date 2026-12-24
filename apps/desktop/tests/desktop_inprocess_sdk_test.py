#!/usr/bin/env python3
"""DLC-106f: desktop in-process backend built via download SDK downloads exact bytes."""
import hashlib
import http.server
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading


def main() -> int:
    consumer = Path(sys.argv[1]).resolve()
    body = bytes((i * 23 + 3) % 253 for i in range(1024 * 1024 + 511))
    expected_sha = hashlib.sha256(body).hexdigest()

    class H(http.server.BaseHTTPRequestHandler):
        def do_HEAD(self):
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Accept-Ranges", "bytes")
            self.end_headers()

        def do_GET(self):
            rng = self.headers.get("Range")
            start, end, status = 0, len(body) - 1, 200
            if rng and rng.startswith("bytes="):
                parts = rng[6:].split("-")
                start = int(parts[0]) if parts[0] else 0
                if len(parts) > 1 and parts[1]:
                    end = min(end, int(parts[1]))
                status = 206
            chunk = body[start:end + 1]
            self.send_response(status)
            if status == 206:
                self.send_header("Content-Range", f"bytes {start}-{end}/{len(body)}")
            self.send_header("Content-Length", str(len(chunk)))
            self.end_headers()
            self.wfile.write(chunk)

        def log_message(self, *a):
            pass

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    out_dir = Path(tempfile.mkdtemp(prefix="falcon-desktop-106f-"))
    try:
        url = f"http://127.0.0.1:{srv.server_address[1]}/dt106f.bin"
        res = subprocess.run([str(consumer), url, str(out_dir), expected_sha],
                             capture_output=True, text=True, timeout=60)
        if res.returncode != 0:
            print("consumer failed:", res.stdout, res.stderr, file=sys.stderr)
            return 1
        produced = list(out_dir.glob("*.bin"))
        if not produced:
            print("no output file produced in", out_dir, file=sys.stderr)
            return 1
        digest = hashlib.sha256(produced[0].read_bytes()).hexdigest()
        if digest != expected_sha:
            print(f"digest mismatch {digest} != {expected_sha}", file=sys.stderr)
            return 1
        print(f"Desktop in-process SDK download OK sha256={digest}")
        return 0
    finally:
        srv.shutdown()
        srv.server_close()
        shutil.rmtree(out_dir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
