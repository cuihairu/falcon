#!/usr/bin/env python3
"""Guard the prototype connection-detail return semantics.

Peer / mirror / DHT chips are reachable from two places: inline task rows in
the queue views (card and table) and the task detail modal. Returning from the
connection detail must go back to the view the user came from, not always to
the task detail modal.

Usage:
  python3 scripts/check_ui_connection_detail_return.py --repo <root>
  python3 scripts/check_ui_connection_detail_return.py --self-test
"""
import argparse
import sys
from pathlib import Path

REQUIRED_PATTERNS = [
    ("origin state", "let connectionOrigin = null;"),
    ("close helper", "function closeConnectionDetail()"),
    ("list return uses back stack", "connectionOrigin === 'list'"),
    ("detail return restores detail main", "$('#detailMain').hidden = false;"),
    ("origin-aware back label", "connectionOrigin === 'list' ? '← 返回列表' : '← 返回详情'"),
    ("back button uses close helper", "backBtn.addEventListener('click', closeConnectionDetail);"),
    ("inline chips mark list origin", "openConnectionDetail(t,kind,'list');"),
    ("detail chips leave default origin", "openConnectionDetail(t,kind));"),
    ("modal back respects connection detail", "if (connectionOrigin) { closeConnectionDetail(); return; }"),
    ("renderDetail resets origin", "connectionOrigin=null;"),
]


def check_app_js(app_js: str) -> list[str]:
    errors = []
    for label, needle in REQUIRED_PATTERNS:
        if needle not in app_js:
            errors.append(f"missing {label}: {needle}")
    if "'← 返回详情'" in app_js and "← 返回列表" not in app_js:
        errors.append("detail return does not distinguish list origin")
    return errors


def self_test() -> int:
    good = "\n".join(needle for _, needle in REQUIRED_PATTERNS)
    bad = good.replace("openConnectionDetail(t,kind,'list');",
                       "openConnectionDetail(t,kind);")
    if check_app_js(good):
        print("self-test failed: good sample rejected", file=sys.stderr)
        return 1
    if not check_app_js(bad):
        print("self-test failed: bad sample accepted", file=sys.stderr)
        return 1
    print(f"UI connection detail return self-test: good 1/1, bad 1/1")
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
    app_js = Path(args.repo) / "docs/design/ui-next/app.js"
    if not app_js.is_file():
        print(f"missing {app_js}", file=sys.stderr)
        return 1
    errors = check_app_js(app_js.read_text(encoding="utf-8"))
    if errors:
        for error in errors:
            print(f"FAIL: {error}", file=sys.stderr)
        return 1
    print("UI connection detail return: clean")
    return 0


if __name__ == "__main__":
    sys.exit(main())
