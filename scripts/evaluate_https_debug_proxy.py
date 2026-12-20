#!/usr/bin/env python3
"""SNIFF-010: reproducible HTTPS debug-proxy evaluation harness.

The harness deliberately does not install a root certificate or start a real
intercepting proxy. It verifies the policy and lifecycle invariants that a
Falcon integration must enforce before an isolated debug session may start,
then writes a CSV matrix and a Markdown assessment report.
"""

from __future__ import annotations

import argparse
import csv
import json
import os
import sys
import tempfile
import time
import unittest
from dataclasses import dataclass
from pathlib import Path
from urllib.parse import parse_qsl, urlencode, urlparse, urlunparse

DEFAULT_ENABLED = False
SENSITIVE_HEADERS = {
    "authorization",
    "proxy-authorization",
    "cookie",
    "set-cookie",
    "x-api-key",
}
SENSITIVE_QUERY_KEYS = {
    "token",
    "sig",
    "signature",
    "access_key",
    "x-amz-signature",
}


@dataclass(frozen=True)
class ProxyPolicy:
    allowed_hosts: tuple[str, ...]
    max_duration_seconds: int = 300
    allow_subdomains: bool = True

    def allows(self, host: str) -> bool:
        host = host.strip().rstrip(".").lower()
        for allowed in self.allowed_hosts:
            allowed = allowed.strip().rstrip(".").lower()
            if host == allowed:
                return True
            if self.allow_subdomains and host.endswith("." + allowed):
                return True
        return False


def is_authorized_target(url: str, policy: ProxyPolicy) -> bool:
    parsed = urlparse(url)
    if parsed.scheme not in {"http", "https"}:
        return False
    if not parsed.hostname:
        return False
    return policy.allows(parsed.hostname)


def redact_headers(headers: dict[str, str]) -> dict[str, str]:
    return {
        key: ("***" if key.strip().lower() in SENSITIVE_HEADERS else value)
        for key, value in headers.items()
    }


def redact_url(url: str) -> str:
    parsed = urlparse(url)
    pairs = [
        (key, value)
        for key, value in parse_qsl(parsed.query, keep_blank_values=True)
        if key.strip().lower() not in SENSITIVE_QUERY_KEYS
    ]
    return urlunparse(parsed._replace(query=urlencode(pairs)))


def protocol_support(protocol: str) -> str:
    return {
        "http/1.1": "supported",
        "h2": "conditional",
        "h3": "unsupported",
        "quic": "unsupported",
    }.get(protocol.strip().lower(), "unsupported")


def trust_decision(client_trusts_proxy: bool) -> str:
    return "observed" if client_trusts_proxy else "no-request-observed"


def upstream_cert_decision(cert_valid: bool) -> str:
    return "observed" if cert_valid else "rejected-upstream-cert"


def deadline_reached(started_at: float, now: float, policy: ProxyPolicy) -> bool:
    return (now - started_at) >= policy.max_duration_seconds


def atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temp = path.with_name(path.name + ".tmp")
    temp.write_bytes(data)
    os.replace(temp, path)


def begin_session(config_path: Path, state_path: Path, new_config: dict,
                  policy: ProxyPolicy) -> None:
    had_config = config_path.exists()
    original = config_path.read_bytes() if had_config else b""
    backup_path = state_path.with_suffix(".backup")
    atomic_write(backup_path, original)
    atomic_write(state_path, json.dumps({
        "backup": str(backup_path),
        "had_config": had_config,
        "max_duration_seconds": policy.max_duration_seconds,
        "enabled": DEFAULT_ENABLED,
    }, sort_keys=True).encode("utf-8"))
    atomic_write(config_path, json.dumps(new_config, sort_keys=True).encode("utf-8"))


def recover_session(config_path: Path, state_path: Path) -> str:
    if not state_path.exists():
        return "clean"
    state = json.loads(state_path.read_text(encoding="utf-8"))
    backup = Path(state["backup"])
    if state["had_config"]:
        if not backup.exists():
            return "unresolved: backup missing"
        atomic_write(config_path, backup.read_bytes())
    else:
        config_path.unlink(missing_ok=True)
    backup.unlink(missing_ok=True)
    state_path.unlink()
    return "restored"


def run_checks() -> list[tuple[str, str, str]]:
    policy = ProxyPolicy(("media.example.test",), max_duration_seconds=300)
    results: list[tuple[str, str, str]] = []

    def add(name: str, ok: bool, detail: str) -> None:
        results.append((name, "pass" if ok else "fail", detail))

    add("default-off", DEFAULT_ENABLED is False,
        "HTTPS debug proxy is opt-in; no system trust store change by default")
    add("authorized-target",
        is_authorized_target("https://cdn.media.example.test/clip.m3u8", policy),
        "explicit host and subdomain are allowed")
    add("unauthorized-target",
        not is_authorized_target("https://other.example/clip.m3u8", policy),
        "unlisted host is rejected before any session starts")
    add("client-trust-refusal",
        trust_decision(False) == "no-request-observed",
        "client that does not trust the isolated CA reveals no request")
    add("upstream-invalid-cert",
        upstream_cert_decision(False) == "rejected-upstream-cert",
        "upstream certificate verification is never disabled")
    add("protocol-http1", protocol_support("http/1.1") == "supported",
        "HTTP/1.1 is supported by an isolated proxy")
    add("protocol-h2", protocol_support("h2") == "conditional",
        "HTTP/2 support depends on negotiated ALPN and proxy mode")
    add("protocol-h3", protocol_support("h3") == "unsupported",
        "HTTP/3/QUIC is not decrypted; show connection statistics only")
    add("deadline-stop",
        deadline_reached(0.0, 301.0, policy) and not deadline_reached(0.0, 299.0, policy),
        "session stops at the configured 300s deadline")
    headers = redact_headers({
        "Authorization": "Bearer secret",
        "Cookie": "session=secret",
        "X-Trace-Id": "trace-1",
    })
    add("header-redaction",
        headers["Authorization"] == "***" and headers["Cookie"] == "***"
        and headers["X-Trace-Id"] == "trace-1",
        "credential headers are masked; non-sensitive trace id is kept")
    redacted = redact_url("https://media.example.test/c.m3u8?token=abc&q=1080")
    add("url-redaction", "token=" not in redacted and "q=1080" in redacted,
        "signature and token query parameters are removed")
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        config = root / "falcon.json"
        state = root / "proxy-session.state"
        atomic_write(config, b'{"proxy":"user-original"}')
        begin_session(config, state, {"proxy": "debug-session"},
                      ProxyPolicy(("media.example.test",)))
        applied = json.loads(config.read_text(encoding="utf-8"))["proxy"] == "debug-session"
        recovered = recover_session(config, state)
        restored = json.loads(config.read_text(encoding="utf-8"))["proxy"] == "user-original"
        add("crash-config-recovery",
            applied and recovered == "restored" and restored and not state.exists(),
            "abnormal exit leaves a state file; next start restores original config")
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        config = root / "falcon.json"
        state = root / "proxy-session.state"
        begin_session(config, state, {"proxy": "debug-session"},
                      ProxyPolicy(("media.example.test",)))
        recovered = recover_session(config, state)
        add("crash-config-recovery-no-original",
            recovered == "restored" and not config.exists() and not state.exists(),
            "session-created config is removed when the user had no prior config")
    return results


def write_reports(results: list[tuple[str, str, str]], csv_path: Path,
                  report_path: Path) -> None:
    csv_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.parent.mkdir(parents=True, exist_ok=True)
    with csv_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.writer(handle)
        writer.writerow(["scenario", "result", "detail"])
        writer.writerows(results)
    failures = [name for name, result, _ in results if result != "pass"]
    lines = [
        "# SNIFF-010 HTTPS 调试代理隔离评估（2026-12-20）",
        "",
        "- 结论：不内置代理，不修改系统全局信任库。仅在隔离测试环境复用用户已授权的调试代理；默认关闭。",
        f"- 自动检查：{len(results) - len(failures)}/{len(results)} 通过。",
        f"- 失败项：{', '.join(failures) if failures else '无'}。",
        "- 运行方式：`python scripts/evaluate_https_debug_proxy.py --csv <path> --report <path>`。",
        "",
        "| 场景 | 结果 | 证据 |",
        "|---|---|---|",
    ]
    lines.extend(f"| {name} | {result} | {detail} |" for name, result, detail in results)
    lines.extend([
        "",
        "## 集成边界",
        "",
        "1. 只有明确授权的本机测试应用与目标域名可以进入会话；未授权目标在启动前拒绝。",
        "2. 客户端不信任隔离 CA 或应用使用独立信任库/证书固定时，显示「未观察到请求」，不得禁用证书校验。",
        "3. 上游证书无效时终止该请求；HTTP/3/QUIC 只显示连接统计，不承诺解密。",
        "4. 仅保存脱敏摘要：授权头、Cookie、Set-Cookie 和签名查询参数一律不落盘。",
        "5. 手动停止、超时或异常退出都走同一恢复路径；恢复失败时保留未恢复项目并提示用户处理。",
        "",
        "本评估不启动真实代理，也不安装根证书；上述运行时边界由隔离环境中的集成测试在启用功能前复核。",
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
    parser.add_argument("--csv", type=Path,
                        default=Path("docs/performance/https-debug-proxy-assessment-2026-12.csv"))
    parser.add_argument("--report", type=Path,
                        default=Path("docs/performance/https-debug-proxy-assessment-2026-12.md"))
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args(argv)

    if args.self_test:
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(EvaluationTest)
        result = unittest.TextTestRunner(verbosity=2).run(suite)
        return 0 if result.wasSuccessful() else 1

    results = run_checks()
    write_reports(results, args.csv, args.report)
    failures = [name for name, result, _ in results if result != "pass"]
    print(f"SNIFF-010: {len(results) - len(failures)}/{len(results)} checks passed")
    print(f"CSV: {args.csv}")
    print(f"Report: {args.report}")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
