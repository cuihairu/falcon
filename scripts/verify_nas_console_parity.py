#!/usr/bin/env python3
"""UI-UX-010: verify OpenWrt LuCI / fnOS device console parity with honest RPC boundaries.

Usage:
  python3 scripts/verify_nas_console_parity.py --repo <root>
  python3 scripts/verify_nas_console_parity.py --self-test
"""
from __future__ import annotations

import argparse
import pathlib
import re
import sys

CBI = pathlib.Path("packaging/openwrt/usr/lib/lua/luci/model/cbi/falcon.lua")
CONTROLLER = pathlib.Path("packaging/openwrt/usr/lib/lua/luci/controller/falcon.lua")
STATUS = pathlib.Path("packaging/openwrt/usr/lib/lua/luci/view/falcon/status.htm")
DAEMON_WEB = pathlib.Path("apps/daemon/src/rpc/web_console_assets.cpp")

UCI_FIELDS = [
    "enabled", "download_dir", "task_db_path", "log_file",
    "max_concurrent", "speed_limit",
    "rpc_listen_host", "rpc_port", "rpc_secret", "allow_origin_all", "mcp_enabled",
]
UCI_GROUPS = ["服务与存储", "传输限制", "连接与访问"]
REAL_RPC_METHODS = [
    "falcon.task.active", "falcon.task.waiting", "falcon.task.stopped",
    "falcon.listDir", "falcon.listStorages", "falcon.listStorageDir",
    "falcon.pairStatus", "falcon.pairStart", "falcon.pairCancel",
    "falcon.pairRemoveDevice",
]


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def check(files: dict[pathlib.Path, str]) -> None:
    cbi = files[CBI]
    controller = files[CONTROLLER]
    status = files[STATUS]
    web = files[DAEMON_WEB]

    # LuCI CBI: 11 UCI fields in 3 prototype groups, no invented fields
    options = re.findall(r"s:option\(\w+,\s*\"([a-z_]+)\"", cbi)
    require(len(options) == 11 and len(set(options)) == 11,
            f"CBI must expose 11 distinct UCI options, got {options}")
    require(set(options) == set(UCI_FIELDS),
            f"CBI option set mismatch: {set(options) ^ set(UCI_FIELDS)}")
    for group in UCI_GROUPS:
        require(cbi.count(f'translate("{group}")') == 1,
                f"CBI missing unique group {group}")

    # LuCI controller: real API routes + real UCI download_dir, no UCI write API
    for route in ("api_status", "api_add", "api_control"):
        require(f'call("{route}")' in controller, f"LuCI controller missing {route}")
    require('out.download_dir = sanitize(' in controller,
            "LuCI status must expose real UCI download_dir")
    require("luci.dispatcher.test_post_security()" in controller,
            "LuCI POST routes must keep CSRF guard")

    # LuCI status view: prototype tabs/filters/retry/log search over real API
    for token in ("data-tab=\"panel\"", "data-tab=\"logs\"", "ftab-settings",
                  "data-filter=\"all\"", "data-filter=\"active\"",
                  "data-filter=\"waiting\"", "data-filter=\"paused\"",
                  'id="fsearch"', 'id="flogsearch"', 'id="fretry"', 'id="fchangedir"',
                  'fetch(API + "/status"', 'data.download_dir'):
        require(token in status, f"LuCI status missing {token}")

    # Daemon web console: 4 fnOS screens backed by real RPC, honest demo boundary
    for token in ("data-screen=\"tasks\"", "data-screen=\"history\"",
                  "data-screen=\"browse\"", "data-screen=\"pair\"",
                  "console-boundary", "reconnect-btn", "history-body",
                  'id="state-filter"', 'id="search"', 'id="no-match"',
                  "暂无下载任务（空队列）", "Docker Compose"):
        require(token in web, f"Daemon console missing {token}")
    require(web.count("暂无历史记录") == 1,
            "Daemon console must show the empty history message only once")
    require(re.search(r"\[hidden\]\s*\{[^}]*display\s*:\s*none\s*!important", web) is not None,
            "Responsive layout must respect hidden panels")
    for method in REAL_RPC_METHODS:
        require(f"'{method}'" in web, f"Daemon console missing real RPC method {method}")
    require("rpc('falcon.uci.set'" not in web and "falcon.compose.deploy" not in web,
            "Daemon console must not invent UCI write or Compose deploy RPC")


def load_repo(repo: pathlib.Path) -> dict[pathlib.Path, str]:
    return {p: (repo / p).read_text(encoding="utf-8")
            for p in (CBI, CONTROLLER, STATUS, DAEMON_WEB)}


def self_test(repo: pathlib.Path) -> None:
    base = load_repo(repo)
    check(base)  # allow: real repo must pass

    mutations = [
        (CBI, lambda s: s.replace('s:option(Value, "speed_limit"',
                                  's:option(Value, "speed_limit_unused"')),
        (CBI, lambda s: s.replace('translate("传输限制")', 'translate("限速")')),
        (CONTROLLER, lambda s: s.replace(
            'out.download_dir = sanitize(uci:get("falcon", "falcon", "download_dir")\n\t\tor "/mnt/downloads", 255)',
            '')),
        (STATUS, lambda s: s.replace('id="flogsearch"', 'id="unused"')),
        (DAEMON_WEB, lambda s: s.replace("'falcon.task.stopped'", "'falcon.task.unknown'")),
        (DAEMON_WEB, lambda s: s.replace("暂无下载任务（空队列）", "rpc('falcon.uci.set', [])")),
        (DAEMON_WEB, lambda s: s.replace("暂无历史记录", "暂无历史记录 暂无历史记录")),
        (DAEMON_WEB, lambda s: s.replace("[hidden]", "[data-hidden]")),
        (DAEMON_WEB, lambda s: s.replace('id="state-filter"', 'id="unused"')),
    ]
    for path, mutate in mutations:
        candidate = dict(base)
        candidate[path] = mutate(base[path])
        try:
            check(candidate)
        except AssertionError:
            continue
        raise AssertionError(f"forbid: mutation #{mutations.index((path, mutate)) + 1} of {path} was not detected")
    print(f"UI-UX-010 self-test: allow 1/1, forbid {len(mutations)}/{len(mutations)} OK")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parent.parent)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    try:
        if args.self_test:
            self_test(args.repo)
        else:
            check(load_repo(args.repo))
            print("UI-UX-010 console parity: OK (11 UCI fields / 3 groups / 10 real RPC methods / honest boundary)")
    except (AssertionError, FileNotFoundError) as exc:
        print(f"UI-UX-010 FAIL: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
