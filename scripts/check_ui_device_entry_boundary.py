#!/usr/bin/env python3
"""Guard the prototype boundary between pairing/sync and storage nodes.

Both sidebar entries remain, but their content must not overlap: Falcon client
pairing and sync live on "配对与同步", NAS/router storage nodes live on
"存储节点", and the local machine card appears only once.

Usage:
  python3 scripts/check_ui_device_entry_boundary.py --repo <root>
  python3 scripts/check_ui_device_entry_boundary.py --self-test
"""
import argparse
import re
import sys
from pathlib import Path


def _section(html: str, name: str) -> str:
    match = re.search(
        r'<section\s+class="screen"\s+data-screen="' + re.escape(name) + r'".*?</section>',
        html, re.S)
    return match.group(0) if match else ""


def _extract_between(text: str, start: str, end: str) -> str:
    i = text.find(start)
    if i < 0:
        return ""
    rest = text[i + len(start):]
    j = rest.find(end)
    return rest if j < 0 else rest[:j]


def check(index_html: str, app_js: str) -> list[str]:
    errors: list[str] = []
    sidebar = _extract_between(index_html, '<nav class="side-scroll"', '</nav>')
    for name, label in [("cross-device", "配对与同步"), ("nas-nodes", "存储节点")]:
        if f'data-screen="{name}"' not in sidebar or label not in sidebar:
            errors.append(f"sidebar missing entry {name} / {label}")

    pairing = _section(index_html, "cross-device")
    nodes = _section(index_html, "nas-nodes")
    if not pairing or not nodes:
        errors.append("missing cross-device or nas-nodes screen")
        return errors

    if pairing.count("本机 · Windows") != 1:
        errors.append("local machine card must appear once in 配对与同步")
    if "本机 · Windows" in nodes:
        errors.append("local machine card duplicated in 存储节点")
    if 'data-go="cross-device"' in nodes or 'data-go="nas-nodes"' in pairing:
        errors.append("pairing and storage node screens must not cross-link")
    for legacy in ["好友消息", "个人词库", "常用语"]:
        if legacy in pairing:
            errors.append(f"legacy social sync item still present: {legacy}")
    for expected in ["下载记录", "跨设备剪贴板", "任务接力"]:
        if expected not in pairing:
            errors.append(f"missing core sync item: {expected}")
    if 'data-status="存储节点"' not in index_html:
        errors.append("status bar should point to 存储节点")
    if 'title="查看在线设备（含本机）"' in index_html:
        errors.append("status bar still describes 存储节点 as including local machine")
    if 'data-go="nas-nodes">存储节点</button>' not in app_js:
        errors.append("settings button label not aligned with 存储节点")
    return errors


def self_test() -> int:
    good_html = (
        '<nav class="side-scroll">'
        '<div class="nav-item" data-screen="cross-device">配对与同步</div>'
        '<div class="nav-item" data-screen="nas-nodes">存储节点</div>'
        '</nav>'
        '<section class="screen" data-screen="cross-device">'
        '本机 · Windows 下载记录 跨设备剪贴板 任务接力</section>'
        '<section class="screen" data-screen="nas-nodes">飞牛 NAS</section>'
        '<button data-status="存储节点" data-go="nas-nodes"></button>'
    )
    good_js = '<button data-go="nas-nodes">存储节点</button>'
    bad_js = '<button data-go="nas-nodes">设备与节点</button>'
    bad_html = good_html.replace('飞牛 NAS', '本机 · Windows <button data-go="cross-device"></button>')
    if check(good_html, good_js):
        print("self-test failed: good sample rejected", file=sys.stderr)
        return 1
    if not check(bad_html, good_js) or not check(good_html, bad_js):
        print("self-test failed: bad sample accepted", file=sys.stderr)
        return 1
    print("UI device entry boundary self-test: good 1/1, bad 2/2")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    if not args.repo:
        parser.error("--repo is required unless --self-test is set")
    root = Path(args.repo)
    index_html = root / "docs/design/ui-next/index.html"
    app_js = root / "docs/design/ui-next/app.js"
    for path in (index_html, app_js):
        if not path.is_file():
            print(f"missing {path}", file=sys.stderr)
            return 1
    errors = check(index_html.read_text(encoding="utf-8"), app_js.read_text(encoding="utf-8"))
    if errors:
        for error in errors:
            print(f"FAIL: {error}", file=sys.stderr)
        return 1
    print("UI device entry boundary: clean")
    return 0


if __name__ == "__main__":
    sys.exit(main())
