#!/usr/bin/env python3
"""DLC-082 / SDK-002 统一下载契约验收。

用同一个本地 HTTP 固定文件，分别经 CLI、daemon JSON-RPC 与桌面进程内后端
执行相同用例（fresh 全量下载、resume 断点续传），逐路径核验 SHA-256。
账号与发现服务均不启动；CLI 使用空配置，daemon 使用 --no-conf，
桌面后端关闭多源发现。
"""

import argparse
import hashlib
import http.server
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.request


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    range_responses = 0
    fixture_etag = '"fixture-etag"'

    def send_response(self, code, message=None):
        if code == 206:
            type(self).range_responses += 1
        super().send_response(code, message)

    def send_head(self):
        path = self.translate_path(self.path)
        if os.path.isdir(path):
            return super().send_head()
        try:
            source = open(path, "rb")
        except OSError:
            self.send_error(404, "File not found")
            return None
        total = os.fstat(source.fileno()).st_size
        rng = self.headers.get("Range")
        start, end, status = 0, total - 1, 200
        if rng and rng.startswith("bytes="):
            parts = rng[6:].split("-", 1)
            start = int(parts[0]) if parts[0] else 0
            if parts[1]:
                end = min(end, int(parts[1]))
            status = 206
        self._range_length = end - start + 1
        if status == 206:
            source.seek(start)
        self.send_response(status)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(self._range_length))
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("ETag", self.fixture_etag)
        self.send_header("Last-Modified",
                         self.date_time_string(os.fstat(source.fileno()).st_mtime))
        self.end_headers()
        return source

    def copyfile(self, source, outputfile):
        remaining = getattr(self, "_range_length", None)
        if remaining is None:
            return super().copyfile(source, outputfile)
        while remaining > 0:
            chunk = source.read(min(64 * 1024, remaining))
            if not chunk:
                break
            outputfile.write(chunk)
            remaining -= len(chunk)

    def log_message(self, *_args):
        pass


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def rpc(port: int, token: str, method: str, params: list):
    body = json.dumps(
        {"jsonrpc": "2.0", "id": 1, "method": method,
         "params": [f"token:{token}", *params]}
    ).encode()
    request = urllib.request.Request(
        f"http://127.0.0.1:{port}/jsonrpc",
        data=body,
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(request, timeout=10) as response:
        payload = json.loads(response.read().decode())
    if "error" in payload:
        raise RuntimeError(f"{method}: {payload['error']}")
    return payload.get("result")


def wait_for_rpc(port: int, token: str, deadline: float):
    while time.time() < deadline:
        try:
            rpc(port, token, "system.listMethods", [])
            return
        except Exception:
            time.sleep(0.1)
    raise RuntimeError("daemon JSON-RPC did not become ready")


def run_checked(argv: list, timeout: int = 120):
    print(f"+ {' '.join(str(a) for a in argv)}", flush=True)
    completed = subprocess.run(
        [str(a) for a in argv], timeout=timeout,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    if completed.stdout:
        print(completed.stdout.rstrip(), flush=True)
    if completed.returncode != 0:
        raise RuntimeError(f"command failed with exit code {completed.returncode}")


def seed_partial(path: Path, payload: bytes, url: str, etag: str) -> None:
    """Create a valid partial prefix plus its stream checkpoint for resume."""
    path.parent.mkdir(parents=True, exist_ok=True)
    prefix = payload[:64 * 1024]
    partial = path.with_name(path.name + ".falcon.tmp")
    partial.write_bytes(prefix)
    url_digest = hashlib.sha256(url.encode("utf-8")).hexdigest()
    # Match C++ std::quoted: delimiters and backslashes inside the value are
    # escaped with a backslash, so a strong ETag keeps its quotes on readback.
    quoted = lambda value: '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'
    checkpoint = path.with_name(partial.name + ".stream-checkpoint")
    checkpoint.write_text(
        f"{len(prefix)} {len(payload)} {quoted(url_digest)} {quoted(etag)}\n",
        encoding="utf-8",
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", required=True)
    parser.add_argument("--daemon", required=True)
    parser.add_argument("--desktop-consumer", required=True)
    parser.add_argument("--work-dir", required=True)
    args = parser.parse_args()

    work = Path(args.work_dir).resolve()
    work.mkdir(parents=True, exist_ok=True)
    fixture_dir = work / "fixture"
    fixture_dir.mkdir(exist_ok=True)
    fixture = fixture_dir / "fixture.bin"
    payload = bytes((i * 31 + 17) % 251 for i in range(1024 * 1024 + 137))
    fixture.write_bytes(payload)
    digest = sha256_file(fixture)

    origin_port = free_port()
    server = http.server.ThreadingHTTPServer(
        ("127.0.0.1", origin_port),
        lambda *a, **kw: QuietHandler(*a, directory=str(fixture_dir), **kw),
    )
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    url = f"http://127.0.0.1:{origin_port}/fixture.bin"

    results = []
    try:
        empty_config = work / "cli-empty.json"
        empty_config.write_text("{}", encoding="utf-8")

        for case_name, resume in (("fresh", False), ("resume", True)):
            case_dir = work / case_name
            shutil.rmtree(case_dir, ignore_errors=True)
            case_dir.mkdir(exist_ok=True)
            range_before = QuietHandler.range_responses

            # 1) CLI：空配置、单连接、禁用多源发现。
            cli_out = case_dir / "cli"
            cli_out.mkdir(exist_ok=True)
            if resume:
                seed_partial(cli_out / "fixture.bin", payload, url, QuietHandler.fixture_etag)
            cli_cmd = [
                args.cli, url, "-d", cli_out, "-o", "fixture.bin",
                "-C", empty_config, "-c", "1", "-q",
            ]
            cli_cmd += ["--continue"] if resume else ["--no-continue"]
            run_checked(cli_cmd)
            cli_digest = sha256_file(cli_out / "fixture.bin")
            results.append((f"{case_name}/cli", cli_digest))
            if cli_digest != digest:
                raise RuntimeError(f"{case_name}: CLI output digest mismatch")
            if resume and QuietHandler.range_responses == range_before:
                raise RuntimeError("resume: CLI did not send any HTTP Range request")
            range_before = QuietHandler.range_responses

            # 2) daemon：--no-conf + 显式关闭 p2sp-share，不经账号或发现服务。
            rpc_port = free_port()
            token = "app-switch-token"
            daemon_out = case_dir / "daemon"
            daemon_out.mkdir(exist_ok=True)
            if resume:
                seed_partial(daemon_out / "fixture.bin", payload, url, QuietHandler.fixture_etag)
            task_db = case_dir / "tasks.db"
            daemon_log = (case_dir / "daemon.log").open("w", encoding="utf-8")
            daemon = subprocess.Popen(
                [str(args.daemon), "--no-conf", "--enable-rpc=true",
                 "--rpc-listen-host", "127.0.0.1",
                 "--rpc-listen-port", str(rpc_port),
                 "--rpc-secret", token,
                 "--task-db", str(task_db),
                 "--working-dir", str(case_dir)],
                stdout=daemon_log, stderr=subprocess.STDOUT,
            )
            try:
                wait_for_rpc(rpc_port, token, time.time() + 20)
                gid = rpc(rpc_port, token, "falcon.task.create", [
                    [url],
                    {"dir": str(daemon_out), "out": "fixture.bin",
                     "continue": "true" if resume else "false",
                     "max-connection-per-server": 1,
                     "expected-sha256": digest, "p2sp-share": "false"},
                ])
                status = ""
                deadline = time.time() + 60
                while time.time() < deadline:
                    snapshot = rpc(rpc_port, token, "falcon.task.get", [gid])
                    status = snapshot.get("status")
                    if status == "complete":
                        break
                    if status == "error":
                        raise RuntimeError(
                            f"{case_name}: daemon task failed: {snapshot.get('errorMessage')}")
                    time.sleep(0.1)
                if status != "complete":
                    raise RuntimeError(f"{case_name}: daemon task did not finish: {status}")
            finally:
                try:
                    rpc(rpc_port, token, "falcon.daemon.shutdown", [])
                except Exception:
                    pass
                try:
                    daemon.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    daemon.terminate()
                    daemon.wait(timeout=10)
                daemon_log.close()
            daemon_digest = sha256_file(daemon_out / "fixture.bin")
            results.append((f"{case_name}/daemon", daemon_digest))
            if daemon_digest != digest:
                raise RuntimeError(f"{case_name}: daemon output digest mismatch")
            if resume and QuietHandler.range_responses == range_before:
                raise RuntimeError("resume: daemon did not send any HTTP Range request")
            range_before = QuietHandler.range_responses

            # 3) 桌面进程内后端：同一 URL、同一摘要，关闭多源发现。
            desktop_out = case_dir / "desktop"
            desktop_out.mkdir(exist_ok=True)
            if resume:
                seed_partial(desktop_out / "fixture.bin", payload, url, QuietHandler.fixture_etag)
            desktop_cmd = [args.desktop_consumer, url, desktop_out, digest]
            if resume:
                desktop_cmd.append("resume")
            run_checked(desktop_cmd, timeout=120)
            desktop_digest = sha256_file(desktop_out / "fixture.bin")
            results.append((f"{case_name}/desktop", desktop_digest))
            if desktop_digest != digest:
                raise RuntimeError(f"{case_name}: desktop output digest mismatch")
            if resume and QuietHandler.range_responses == range_before:
                raise RuntimeError("resume: desktop did not send any HTTP Range request")
            range_before = QuietHandler.range_responses
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)

    report = work / "app-switch-results.csv"
    with report.open("w", encoding="utf-8", newline="") as stream:
        stream.write("case,sha256,matches_fixture\n")
        for label, value in results:
            stream.write(f"{label},{value},{str(value == digest).lower()}\n")

    print(f"fixture sha256={digest}; range_responses={QuietHandler.range_responses}")
    for label, value in results:
        print(f"{label}: {value}")
    print(f"results: {report}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
