#!/usr/bin/env python3
"""SNIFF-009: default-off local network observation verification.

The verifier reads process-attributed TCP rows from an OS connection table,
applies an explicit scope, and records only cleartext HTTP *connection clues*.
It never fabricates URLs, file names, or download candidates from encrypted
traffic. Real sampling is opt-in; the self-test uses injected tables and needs
no elevated privileges or network access.
"""

from __future__ import annotations

import argparse
import csv
import json
import subprocess
import sys
import time
import unittest
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

DEFAULT_ENABLED = False
LOOPBACK_HOSTS = {"127.0.0.1", "::1", "localhost", "[::1]"}


@dataclass(frozen=True)
class Connection:
    protocol: str
    local: str
    remote: str
    state: str
    pid: int
    remote_host: str
    remote_port: int


@dataclass(frozen=True)
class ObservationPolicy:
    enabled: bool = DEFAULT_ENABLED
    allowed_pids: tuple[int, ...] = ()
    allowed_hosts: tuple[str, ...] = ()
    max_duration_seconds: int = 10
    poll_interval_seconds: float = 0.5
    include_loopback: bool = False
    http_ports: tuple[int, ...] = (80,)


def parse_endpoint(value: str) -> tuple[str, int]:
    text = value.strip()
    if text.startswith("[") and "]" in text:
        close = text.index("]")
        host = text[1:close]
        port_text = text[close + 1:].lstrip(":")
    else:
        host, port_text = text.rsplit(":", 1)
    return host, int(port_text)


def is_loopback(host: str) -> bool:
    normalized = host.strip().lower().rstrip(".")
    return normalized in LOOPBACK_HOSTS or normalized.startswith("127.")


def parse_netstat(text: str) -> list[Connection]:
    rows: list[Connection] = []
    for line in text.splitlines():
        parts = line.split()
        if len(parts) < 4 or parts[0].upper() not in {"TCP", "UDP"}:
            continue
        protocol = parts[0].upper()
        if protocol == "TCP":
            if len(parts) < 5 or not parts[4].isdigit():
                continue
            local, remote, state, pid_text = parts[1], parts[2], parts[3], parts[4]
        else:
            if len(parts) < 4 or not parts[3].isdigit():
                continue
            local, remote, state, pid_text = parts[1], parts[2], "", parts[3]
        try:
            remote_host, remote_port = parse_endpoint(remote)
        except (ValueError, IndexError):
            continue
        rows.append(Connection(
            protocol=protocol,
            local=local,
            remote=remote,
            state=state,
            pid=int(pid_text),
            remote_host=remote_host,
            remote_port=remote_port,
        ))
    return rows


def default_runner(args: list[str]) -> str:
    completed = subprocess.run(
        args, capture_output=True, timeout=10, check=False
    )

    def decode(value: bytes | str | None) -> str:
        if value is None:
            return ""
        if isinstance(value, bytes):
            return value.decode("utf-8", errors="replace")
        return value

    stdout = decode(completed.stdout)
    if completed.returncode != 0:
        raise RuntimeError(
            f"command failed ({completed.returncode}): {decode(completed.stderr).strip()}"
        )
    return stdout


def resolve_process(pid: int, runner: Callable[[list[str]], str]) -> tuple[str, str]:
    try:
        output = runner([
            "tasklist", "/FI", f"PID eq {pid}", "/FO", "CSV", "/NH"
        ])
    except Exception as exc:  # noqa: BLE001 - permission and tool failures are data
        return "unknown", f"permission-or-tool-error: {type(exc).__name__}"
    for line in output.splitlines():
        if not line.strip().startswith('"'):
            continue
        name = line.split(",", 1)[0].strip().strip('"')
        if name:
            return name, "resolved"
    return "unknown", "no-process-row"


def in_scope(connection: Connection, policy: ObservationPolicy) -> bool:
    if not policy.enabled:
        return False
    if not policy.include_loopback and (
        is_loopback(connection.remote_host) or is_loopback(connection.local.split(":")[0])
    ):
        return False
    if policy.allowed_pids and connection.pid not in policy.allowed_pids:
        return False
    if policy.allowed_hosts:
        allowed = {host.strip().lower().rstrip(".") for host in policy.allowed_hosts}
        if connection.remote_host.strip().lower().rstrip(".") not in allowed:
            return False
    return True


def build_candidate(connection: Connection, process: str,
                    process_status: str, policy: ObservationPolicy) -> dict[str, object]:
    cleartext = connection.remote_port in policy.http_ports
    return {
        "kind": "cleartext-http-connection" if cleartext else "other-connection",
        "remote_host": connection.remote_host,
        "remote_port": connection.remote_port,
        "protocol": connection.protocol,
        "state": connection.state,
        "pid": connection.pid,
        "process": process,
        "process_status": process_status,
        # Intentionally no url/path/file_name: an endpoint is not a resource.
    }


def observe_once(runner: Callable[[list[str]], str],
                 policy: ObservationPolicy) -> tuple[list[dict[str, object]], int, int]:
    rows = parse_netstat(runner(["netstat", "-ano", "-p", "TCP"]))
    selected = [row for row in rows if in_scope(row, policy)]
    candidates = []
    for row in selected:
        process, status = resolve_process(row.pid, runner)
        candidates.append(build_candidate(row, process, status, policy))
    return candidates, len(rows), len(selected)


def candidate_key(item: dict[str, object]) -> tuple[object, ...]:
    return (
        item["kind"], item["remote_host"], item["remote_port"],
        item["pid"], item["process"], item["process_status"],
    )


def run_session(runner: Callable[[list[str]], str], policy: ObservationPolicy,
                now: Callable[[], float] = time.monotonic,
                sleep: Callable[[float], None] = time.sleep,
                should_stop: Callable[[], bool] = lambda: False,
                ) -> dict[str, object]:
    if not policy.enabled:
        return {
            "enabled": False,
            "stop_reason": "default-off",
            "rows_seen": 0,
            "in_scope": 0,
            "candidates": [],
        }
    started = now()
    candidates: list[dict[str, object]] = []
    seen: set[tuple[object, ...]] = set()
    rows_seen = 0
    in_scope = 0
    stop_reason = "cancelled"
    while True:
        if should_stop():
            stop_reason = "cancelled"
            break
        if now() - started >= policy.max_duration_seconds:
            stop_reason = "deadline"
            break
        batch, rows, selected = observe_once(runner, policy)
        rows_seen = max(rows_seen, rows)
        in_scope = max(in_scope, selected)
        for item in batch:
            key = candidate_key(item)
            if key not in seen:
                seen.add(key)
                candidates.append(item)
        sleep(policy.poll_interval_seconds)
    return {
        "enabled": True,
        "stop_reason": stop_reason,
        "rows_seen": rows_seen,
        "in_scope": in_scope,
        "candidates": candidates,
    }


def run_checks() -> list[tuple[str, str, str]]:
    netstat = "\n".join([
        "Proto  Local Address          Foreign Address        State           PID",
        "TCP    127.0.0.1:51000        127.0.0.1:80           ESTABLISHED     1234",
        "TCP    192.168.1.20:51001     93.184.216.34:80       ESTABLISHED     1234",
        "TCP    192.168.1.20:51002     1.1.1.1:443            ESTABLISHED     5678",
        "TCP    192.168.1.20:51003     10.0.0.8:80            TIME_WAIT       4242",
    ])
    results: list[tuple[str, str, str]] = []

    def add(name: str, ok: bool, detail: str) -> None:
        results.append((name, "pass" if ok else "fail", detail))

    def runner(args: list[str]) -> str:
        if args[0] == "netstat":
            return netstat
        if args[0] == "tasklist":
            pid_text = next(
                (part.rsplit(" ", 1)[1] for part in args if part.startswith("PID eq ")),
                "",
            )
            if pid_text == "4242":
                raise PermissionError("access denied")
            return f'"chrome.exe","{pid_text}","Console","1","100 K"\n'
        raise AssertionError(f"unexpected command: {args}")

    policy = ObservationPolicy(
        enabled=True,
        allowed_pids=(1234, 4242),
        allowed_hosts=("93.184.216.34", "10.0.0.8"),
        max_duration_seconds=60,
    )

    add("default-off", DEFAULT_ENABLED is False,
        "real sampling requires --enable; no connection table is read by default")
    rows = parse_netstat(netstat)
    add("parse-netstat", len(rows) == 4 and rows[1].remote_port == 80,
        "netstat TCP rows parse into endpoint, state and owning PID")
    process, status = resolve_process(1234, runner)
    add("process-attribution", process == "chrome.exe" and status == "resolved",
        "tasklist CSV resolves the owning process name")
    _, denied = resolve_process(4242, runner)
    add("permission-failure", denied.startswith("permission-or-tool-error"),
        "protected or inaccessible process is reported unknown, never guessed")
    selected = [row for row in rows if in_scope(row, policy)]
    add("scope-pid", all(row.pid in policy.allowed_pids for row in selected),
        "allowed PID filter excludes other applications")
    add("scope-host", {row.remote_host for row in selected} == {"93.184.216.34", "10.0.0.8"},
        "allowed host filter excludes unlisted endpoints")
    add("loopback-excluded",
        all(not is_loopback(row.remote_host) for row in selected),
        "loopback connections are excluded unless explicitly enabled")
    candidates, _, _ = observe_once(runner, policy)
    http = [item for item in candidates if item["kind"] == "cleartext-http-connection"]
    add("cleartext-http-only", len(http) == 2 and all(item["remote_port"] == 80 for item in http),
        "only remote port 80 becomes a cleartext HTTP clue; TLS port 443 stays generic")
    add("no-url-fabrication",
        all("url" not in item and "file_name" not in item for item in candidates),
        "an endpoint never becomes a URL, file name, or download candidate")
    tick = {"now": 0.0}

    def advancing_now() -> float:
        tick["now"] += 20.0
        return tick["now"]

    session = run_session(
        runner,
        ObservationPolicy(enabled=True, max_duration_seconds=30, poll_interval_seconds=0),
        now=advancing_now,
        sleep=lambda _: None,
    )
    add("deadline-stop", session["stop_reason"] == "deadline",
        "session stops at the configured deadline")
    cancelled = run_session(
        runner,
        ObservationPolicy(enabled=True, max_duration_seconds=30),
        now=lambda: 0.0,
        sleep=lambda _: None,
        should_stop=lambda: True,
    )
    add("cancel-stop", cancelled["stop_reason"] == "cancelled" and not cancelled["candidates"],
        "explicit stop returns before reading the connection table")
    add("report-privacy",
        all(key not in json.dumps(candidates) for key in ("Cookie", "Authorization", "token")),
        "candidate records contain no credentials or request headers")
    return results


def write_reports(results: list[tuple[str, str, str]], sample: dict[str, object],
                  csv_path: Path, report_path: Path) -> None:
    csv_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.parent.mkdir(parents=True, exist_ok=True)
    with csv_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle)
        writer.writerow(["scenario", "result", "detail"])
        writer.writerows(results)
    failures = [name for name, result, _ in results if result != "pass"]
    lines = [
        "# SNIFF-009 本机网络观察验证（2026-12-20）",
        "",
        "- 结论：默认关闭；显式开启后只读取本机 TCP 连接表，按应用 PID 与允许主机/端口范围收口。",
        "- 明文 HTTP 只记录端口 80 的连接线索，不从端点虚构 URL、文件名或下载地址；TLS 连接只显示通用连接。",
        f"- 自动检查：{len(results) - len(failures)}/{len(results)} 通过。",
        f"- 失败项：{', '.join(failures) if failures else '无'}。",
        "",
        "| 场景 | 结果 | 证据 |",
        "|---|---|---|",
    ]
    lines.extend(f"| {name} | {result} | {detail} |" for name, result, detail in results)
    lines.extend([
        "",
        "## 本机采样摘要",
        "",
        f"- 本次采样：{sample.get('stop_reason', 'not-run')}。",
        f"- 观察时长：{sample.get('duration_seconds', 0)} 秒。",
        f"- 连接表行数：{sample.get('rows_seen', 0)}；范围内行数：{sample.get('in_scope', 0)}。",
        f"- 去重候选：{sample.get('unique_candidates', 0)}；明文 HTTP 连接线索：{sample.get('cleartext_http', 0)}。",
        "- 报告默认不输出端点、进程名或原始行；这些字段只存在于进程内候选，未写入证据文件。",
        "",
        "## 边界",
        "",
        "1. 进程归属依赖系统接口；受保护进程解析失败时显示 unknown，不猜测应用。",
        "2. 范围隔离由允许 PID 与允许主机共同决定，loopback 默认排除。",
        "3. 手动停止、超时与权限失败都收口到同一停止路径，不持续读取连接表。",
        "4. 本验证不抓包、不解密 TLS、不安装驱动，也不生成下载任务。",
        "",
    ])
    report_path.write_text("\n".join(lines), encoding="utf-8")


class EvaluationTest(unittest.TestCase):
    def test_all_checks_pass(self) -> None:
        results = run_checks()
        self.assertTrue(results)
        self.assertTrue(all(result == "pass" for _, result, _ in results), results)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--enable", action="store_true",
                        help="actually read the local connection table (default off)")
    parser.add_argument("--duration", type=int, default=2)
    parser.add_argument("--csv", type=Path,
                        default=Path("docs/performance/local-network-observation-2026-12.csv"))
    parser.add_argument("--report", type=Path,
                        default=Path("docs/performance/local-network-observation-2026-12.md"))
    args = parser.parse_args(argv)

    if args.self_test:
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(EvaluationTest)
        result = unittest.TextTestRunner(verbosity=2).run(suite)
        return 0 if result.wasSuccessful() else 1

    results = run_checks()
    sample: dict[str, object] = {
        "stop_reason": "not-run",
        "duration_seconds": 0,
        "rows_seen": 0,
        "in_scope": 0,
        "unique_candidates": 0,
        "cleartext_http": 0,
    }
    policy = ObservationPolicy(
        enabled=args.enable,
        max_duration_seconds=max(1, args.duration),
        poll_interval_seconds=0.5,
    )
    if args.enable:
        session = run_session(default_runner, policy)
        sample = {
            "stop_reason": session["stop_reason"],
            "duration_seconds": args.duration,
            "rows_seen": session["rows_seen"],
            "in_scope": session["in_scope"],
            "unique_candidates": len(session["candidates"]),
            "cleartext_http": sum(
                1 for item in session["candidates"]
                if item["kind"] == "cleartext-http-connection"
            ),
        }
    write_reports(results, sample, args.csv, args.report)
    failures = [name for name, result, _ in results if result != "pass"]
    print(f"SNIFF-009: {len(results) - len(failures)}/{len(results)} checks passed")
    print(f"CSV: {args.csv}")
    print(f"Report: {args.report}")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
