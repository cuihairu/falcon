#!/usr/bin/env python3
"""DLC-105d: interrupt daemon download helper before publish and after commit, verify recovery."""
import hashlib
import http.server
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import json
import urllib.request


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def rpc(port: int, token: str, method: str, params: list):
    body = json.dumps({
        "jsonrpc": "2.0", "id": 1, "method": method,
        "params": [f"token:{token}", *params],
    }).encode()
    req = urllib.request.Request(
        f"http://127.0.0.1:{port}/jsonrpc", data=body,
        headers={"Content-Type": "application/json"}, method="POST")
    with urllib.request.urlopen(req, timeout=10) as resp:
        payload = json.loads(resp.read().decode())
    if "error" in payload:
        raise RuntimeError(f"{method}: {payload['error']}")
    return payload.get("result")


def wait_rpc(port: int, token: str, deadline: float):
    while time.time() < deadline:
        try:
            rpc(port, token, "system.listMethods", [])
            return
        except Exception:
            time.sleep(0.1)
    raise RuntimeError("daemon RPC not ready")


def main() -> int:
    daemon_bin = Path(sys.argv[1]).resolve()
    helper_bin = Path(sys.argv[2]).resolve()

    payload = bytes((i * 29 + 7) % 256 for i in range(2 * 1024 * 1024 + 777))
    sha = hashlib.sha256(payload).hexdigest()
    gets = []

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_HEAD(self):
            self.send_response(200)
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("ETag", '"105d-strong"')
            self.end_headers()

        def do_GET(self):
            gets.append((time.time(), self.headers.get("Range", "")))
            rng = self.headers.get("Range")
            start, end, status = 0, len(payload) - 1, 200
            if rng and rng.startswith("bytes="):
                parts = rng[6:].split("-")
                start = int(parts[0]) if parts[0] else 0
                if len(parts) > 1 and parts[1]:
                    end = min(end, int(parts[1]))
                status = 206
            chunk = payload[start:end + 1]
            self.send_response(status)
            if status == 206:
                self.send_header("Content-Range", f"bytes {start}-{end}/{len(payload)}")
            self.send_header("Content-Length", str(len(chunk)))
            self.end_headers()
            self.wfile.write(chunk)

        def log_message(self, *a):
            pass

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{srv.server_address[1]}/artifact105d.bin"

    tmp = Path(tempfile.mkdtemp(prefix="falcon-105d-"))
    token = "105d-token"
    out_dir = tmp / "downloads"
    out_dir.mkdir()
    sentinel = out_dir / "unrelated-user-file.txt"
    sentinel_bytes = b"DO NOT OVERWRITE UNRELATED FILE"
    sentinel.write_bytes(sentinel_bytes)

    try:
        # ---------------- Scenario A: 发布前中断 ----------------
        out_a = out_dir / "case-a.bin"
        db_a = tmp / "tasks-a.db"
        ra = subprocess.run([
            str(helper_bin), "--mode", "before_publish", "--task-db", str(db_a),
            "--out", str(out_a), "--url", url, "--sha", sha, "--size", str(len(payload))],
            capture_output=True, text=True, timeout=60)
        assert ra.returncode == 137, (
            f"before_publish helper did not abort at point: rc={ra.returncode} "
            f"stdout={ra.stdout[-500:]} stderr={ra.stderr[-800:]}")
        assert not out_a.exists(), "case A target already renamed before interruption"
        assert sentinel.read_bytes() == sentinel_bytes

        # 重启真实 daemon 恢复（任务库同一份）
        port_a = free_port()
        log_a = (tmp / "daemon-a.log").open("w", encoding="utf-8")
        pa = subprocess.Popen([
            str(daemon_bin), "--no-conf", "--enable-rpc=true",
            "--rpc-listen-host", "127.0.0.1", "--rpc-listen-port", str(port_a),
            "--rpc-secret", token, "--task-db", str(db_a),
            "--working-dir", str(tmp)], stdout=log_a, stderr=subprocess.STDOUT)
        try:
            wait_rpc(port_a, token, time.time() + 25)
            deadline = time.time() + 45
            found_a = None
            last_err = ""
            while time.time() < deadline:
                for gid in range(1, 6):
                    try:
                        snap = rpc(port_a, token, "falcon.task.get", [f"{gid:016x}"])
                    except Exception as ex:
                        last_err = str(ex)
                        continue
                    if snap and snap.get("status") == "error":
                        raise RuntimeError(f"case A task failed after restart: {snap.get('errorMessage')}")
                    if snap and snap.get("status") == "complete":
                        found_a = snap
                        break
                if found_a:
                    break
                time.sleep(0.1)
            assert found_a is not None, f"case A task did not recover to complete (last_err={last_err})"
            assert out_a.read_bytes() == payload
            assert sentinel.read_bytes() == sentinel_bytes
            try:
                rpc(port_a, token, "falcon.daemon.shutdown", [])
            except Exception:
                pass
            pa.wait(timeout=15)
        finally:
            log_a.close()
            if pa.poll() is None:
                pa.terminate()
                pa.wait(timeout=8)

        # ---------------- Scenario B: 发布后尚未更新任务库中断 ----------------
        out_b = out_dir / "case-b.bin"
        db_b = tmp / "tasks-b.db"
        rb = subprocess.run([
            str(helper_bin), "--mode", "after_commit", "--task-db", str(db_b),
            "--out", str(out_b), "--url", url, "--sha", sha, "--size", str(len(payload))],
            capture_output=True, text=True, timeout=60)
        assert rb.returncode == 137, (
            f"after_commit helper did not abort at point: rc={rb.returncode} "
            f"stdout={rb.stdout[-500:]} stderr={rb.stderr[-800:]}")
        assert out_b.is_file() and out_b.read_bytes() == payload, "case B output not published at abort"
        intent_b = Path(str(out_b) + ".falcon.commit")
        assert intent_b.exists(), "case B commit intent should remain (task DB not updated)"
        assert sentinel.read_bytes() == sentinel_bytes

        gets_before_restart = len(gets)
        port_b = free_port()
        log_b = (tmp / "daemon-b.log").open("w", encoding="utf-8")
        pb = subprocess.Popen([
            str(daemon_bin), "--no-conf", "--enable-rpc=true",
            "--rpc-listen-host", "127.0.0.1", "--rpc-listen-port", str(port_b),
            "--rpc-secret", token, "--task-db", str(db_b),
            "--working-dir", str(tmp)], stdout=log_b, stderr=subprocess.STDOUT)
        try:
            wait_rpc(port_b, token, time.time() + 25)
            deadline = time.time() + 40
            found_b = None
            last_err_b = ""
            while time.time() < deadline:
                for gid in range(1, 6):
                    try:
                        snap = rpc(port_b, token, "falcon.task.get", [f"{gid:016x}"])
                    except Exception as ex:
                        last_err_b = str(ex)
                        continue
                    if snap and snap.get("status") == "error":
                        raise RuntimeError(f"case B task failed after restart: {snap.get('errorMessage')}")
                    if snap and snap.get("status") == "complete":
                        found_b = snap
                if found_b and not intent_b.exists():
                    break
                time.sleep(0.1)
            assert found_b is not None and not intent_b.exists(), (
                f"case B published output not reconciled to complete cleanly (last_err={last_err_b}, intent_exists={intent_b.exists()})")
            # 已发布成品零重下：重启后服务器 GET 请求数零增长
            assert len(gets) == gets_before_restart, (
                f"case B re-downloaded already published file: "
                f"{len(gets) - gets_before_restart} new GETs after restart")
            assert out_b.read_bytes() == payload
            assert sentinel.read_bytes() == sentinel_bytes
            try:
                rpc(port_b, token, "falcon.daemon.shutdown", [])
            except Exception:
                pass
            pb.wait(timeout=15)
        finally:
            log_b.close()
            if pb.poll() is None:
                pb.terminate()
                pb.wait(timeout=8)
    except Exception as e:
        print(f"DLC-105d FAILED: {e}", file=sys.stderr)
        return 1
    finally:
        srv.shutdown()
        srv.server_close()
        shutil.rmtree(tmp, ignore_errors=True)

    print("DLC-105d both interruption points recovered cleanly (case B zero re-download GETs)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
