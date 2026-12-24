#!/usr/bin/env python3
"""DLC-106g: daemon uses download SDK, no process-global source/store; RPC create/recover/shutdown."""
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


def static_source_check(daemon_src: Path) -> None:
    text = daemon_src.read_text(encoding="utf-8")
    for line in text.splitlines():
        s = line.strip()
        if s.startswith("//") or s.startswith("*"):
            continue
        if "falcon::protocols::set_pull_segment_store(" in s or "set_pull_segment_store(" in s:
            raise RuntimeError(f"process-global segment store setter remains: {s}")
        if "falcon::protocols::set_pull_source_provider(" in s or ("set_pull_source_provider(" in s and "engine.set_pull_source_provider(" not in s):
            raise RuntimeError(f"process-global source provider setter remains: {s}")
        if "register_builtin_protocol_handlers" in s:
            raise RuntimeError(f"duplicate builtin handler registration remains: {s}")
    if "create_download_engine(" not in text:
        raise RuntimeError("daemon main.cpp does not call create_download_engine")


def main() -> int:
    daemon_bin = Path(sys.argv[1]).resolve()
    daemon_src = Path(sys.argv[2]).resolve()
    static_source_check(daemon_src)

    payload = bytes((i * 19 + 5) % 256 for i in range(3 * 1024 * 1024 + 57))
    expected_sha = hashlib.sha256(payload).hexdigest()

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_HEAD(self):
            self.send_response(200)
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("ETag", '"dlc106g-v1"')
            self.end_headers()

        def do_GET(self):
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
            self.send_header("ETag", '"dlc106g-v1"')
            self.end_headers()
            self.wfile.write(chunk)

        def log_message(self, *args):
            pass

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{srv.server_address[1]}/sdk106g.bin"

    tmp = Path(tempfile.mkdtemp(prefix="falcon-daemon-106g-"))
    rpc_port = free_port()
    token = "dlc106g-token"
    task_db = tmp / "tasks.db"
    out_dir = tmp / "downloads"
    out_dir.mkdir()

    first_gid = None
    def spawn_and_run():
        nonlocal first_gid
        log = (tmp / "daemon.log").open("a", encoding="utf-8")
        proc = subprocess.Popen([
            str(daemon_bin), "--no-conf", "--enable-rpc=true",
            "--rpc-listen-host", "127.0.0.1", "--rpc-listen-port", str(rpc_port),
            "--rpc-secret", token, "--task-db", str(task_db),
            "--working-dir", str(tmp)],
            stdout=log, stderr=subprocess.STDOUT)
        try:
            wait_rpc(rpc_port, token, time.time() + 25)
            gid = rpc(rpc_port, token, "falcon.task.create", [
                [url], {"dir": str(out_dir), "out": "sdk106g.bin",
                        "continue": "false", "max-connection-per-server": "1"}])
            first_gid = gid
            deadline = time.time() + 45
            while time.time() < deadline:
                snap = rpc(rpc_port, token, "falcon.task.get", [gid])
                st = snap.get("status")
                if st == "complete":
                    break
                if st == "error":
                    raise RuntimeError(f"task failed: {snap.get('errorMessage')}")
                time.sleep(0.1)
            if st != "complete":
                raise RuntimeError(f"task did not complete: {st}")
            got_sha = hashlib.sha256((out_dir / "sdk106g.bin").read_bytes()).hexdigest()
            assert got_sha == expected_sha, f"sha mismatch {got_sha} != {expected_sha}"
            try:
                rpc(rpc_port, token, "falcon.daemon.shutdown", [])
            except Exception:
                pass
            rc = proc.wait(timeout=15)
            assert rc == 0, f"daemon exited with code {rc}"
        finally:
            log.close()
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait(timeout=5)

    try:
        # 第一次：创建并完成 + 优雅关机
        spawn_and_run()
        # 第二次：同一 SQLite 任务库重启恢复，任务记录仍在；再关机
        log2 = (tmp / "daemon2.log").open("w", encoding="utf-8")
        p2 = subprocess.Popen([
            str(daemon_bin), "--no-conf", "--enable-rpc=true",
            "--rpc-listen-host", "127.0.0.1", "--rpc-listen-port", str(rpc_port),
            "--rpc-secret", token, "--task-db", str(task_db),
            "--working-dir", str(tmp)], stdout=log2, stderr=subprocess.STDOUT)
        try:
            wait_rpc(rpc_port, token, time.time() + 25)
            snap = rpc(rpc_port, token, "falcon.task.get", [first_gid])
            st = str(snap.get("status")) if snap else ""
            assert st.lower() in ("complete", "completed"), f"persisted task not recovered complete after restart: {snap}"
            try:
                rpc(rpc_port, token, "falcon.daemon.shutdown", [])
            except Exception:
                pass
            p2.wait(timeout=15)
        finally:
            log2.close()
            if p2.poll() is None:
                p2.terminate()
                p2.wait(timeout=8)
    except Exception as e:
        print(f"DLC-106g test FAILED: {e}", file=sys.stderr)
        return 1
    finally:
        srv.shutdown()
        srv.server_close()
        shutil.rmtree(tmp, ignore_errors=True)
    print("DLC-106g daemon SDK create/recover/shutdown OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
