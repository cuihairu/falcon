#!/usr/bin/env python3
"""Guard tray context-menu parity between the ui-next prototype and Qt.

Pins the Falcon eagle brand icon, item labels, right-aligned shortcut hints,
and the exact spacing tokens (.tray-menu / .tm-head / .tm-item / .tm-sep /
.tm-sub) in both QSS themes and build_tray_menu().

Usage:
  python3 scripts/check_ui_tray_menu_parity.py --repo <root>
  python3 scripts/check_ui_tray_menu_parity.py --self-test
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


def _css_block(css: str, selector: str) -> str:
    i = css.find(selector)
    if i < 0:
        return ""
    j = css.find('}', i)
    return "" if j < 0 else css[i:j]


def _qss_block(qss: str, selector: str) -> str:
    i = qss.find(selector)
    if i < 0:
        return ""
    # QSS uses {{token}} placeholders, so the first '}' is not the block end.
    j = qss.find("\n}", i)
    return "" if j < 0 else qss[i:j]


def _norm(text: str) -> str:
    return re.sub(r"\s+", "", text)


def check(proto_html: str, proto_css: str, light_qss: str, dark_qss: str,
          tray_menu_cpp: str) -> list[str]:
    errors: list[str] = []
    tray = _section(proto_html, "tray-windows")
    if not tray:
        return ["prototype missing tray-windows screen"]

    if '#i-falcon' not in _css_block(proto_html, '<div class="tm-head">') and \
            '#i-falcon' not in tray.split('<div class="tm-head">', 1)[-1].split('</div>', 2)[0]:
        errors.append("prototype tray head missing Falcon eagle icon")
    for label in ["显示 / 隐藏主界面", "左键单击", "新建下载", "Ctrl N", "全部暂停",
                  "继续已暂停任务", "展示传送码", "悬浮速度窗", "永久关闭", "总显示",
                  "仅下载时显示", "开机自动启动", "设置", "退出 Falcon"]:
        if label not in tray:
            errors.append(f"prototype tray menu missing label: {label}")
    sub = _css_block(proto_html, '<div class="tm-sub" id="trayFloatOptions"')
    if "hidden" in sub.split('>', 1)[0]:
        errors.append("prototype tray float submenu should be visible by default")

    proto_expectations = [
        (".tray-menu {", ["width: 232px;", "padding: 6px;", "border-radius: 9px;"]),
        (".tm-brand {", ["gap: 6px;"]),
        (".tm-brand svg {", ["width: 16px;", "height: 16px;", "color: var(--accent);"]),
        (".tm-head {", ["padding: 7px 9px 9px;", "margin-bottom: 5px;", "gap: 2px;"]),
        (".tm-item {", ["padding: 5px 9px;", "border-radius: 6px;", "font-size: 13px;"]),
        (".tm-sep {", ["height: 1px;", "margin: 5px 4px;"]),
        (".tm-sub {", ["width: 146px;", "padding: 5px;", "border-radius: 8px;"]),
    ]
    for selector, expected in proto_expectations:
        block = _css_block(proto_css, selector)
        for token in expected:
            if _norm(token) not in _norm(block):
                errors.append(f"prototype CSS {selector} missing {token}")

    qss_expectations = [
        ("QMenu#trayMenu {", ["min-width: 232px;", "padding: 6px;", "border-radius: 9px;"]),
        ("QMenu#trayMenu::item {", ["padding: 5px 9px 5px 9px;", "margin: 0;",
                                    "border-radius: 6px;", "font-size: 13px;"]),
        ("QMenu#trayMenu::separator {", ["margin: 5px 4px;"]),
        ("QMenu#trayMenu::indicator {", ["subcontrol-position: right center;",
                                        "width: 12px;", "height: 12px;"]),
        ("QMenu#trayMenuSub {", ["min-width: 146px;", "padding: 5px;", "border-radius: 8px;"]),
        ("QLabel#trayMenuBrand {", ["font-size: 13px;", "font-weight: 750;"]),
        ("QLabel#trayMenuSummary {", ["font-size: 11px;"]),
    ]
    for theme, qss in [("light", light_qss), ("dark", dark_qss)]:
        for selector, expected in qss_expectations:
            block = _qss_block(qss, selector)
            for token in expected:
                if _norm(token) not in _norm(block):
                    errors.append(f"{theme} QSS {selector} missing {token}")
        if re.search(r"font-size:\s*\d+\.\d+px", qss):
            errors.append(f"{theme} QSS uses fractional pixel font-size "
                          "(blurry under Windows PreferFullHinting)")

    for token in ["FalconGlyph", "ColorRole::Accent", "QSize(16, 16)",
                  "setMinimumWidth(232)", "setContentsMargins(9, 7, 9, 14)",
                  "setSpacing(2)", "brand_row->setSpacing(6)",
                  "左键单击", "Ctrl N", "新建下载", "Id::Bolt"]:
        if token not in tray_menu_cpp:
            errors.append(f"tray_menu.cpp missing {token}")
    if "setMaximumWidth" in tray_menu_cpp:
        errors.append("tray_menu.cpp must not cap popup width (clips right-aligned hints)")
    if "（%1）" in tray_menu_cpp:
        errors.append("tray_menu.cpp must not append queue counts to labels")
    return errors


def _self_test() -> int:
    root = Path(__file__).resolve().parents[1]
    html = (root / "docs/design/ui-next/index.html").read_text(encoding="utf-8")
    css = (root / "docs/design/ui-next/styles.css").read_text(encoding="utf-8")
    light = (root / "apps/desktop/resources/styles/fluent_light.qss").read_text(encoding="utf-8")
    dark = (root / "apps/desktop/resources/styles/fluent_dark.qss").read_text(encoding="utf-8")
    cpp = (root / "apps/desktop/src/widgets/tray_menu.cpp").read_text(encoding="utf-8")
    allow = check(html, css, light, dark, cpp)
    forbid = check(html, css.replace("width: 232px;", "width: 300px;", 1),
                   light, dark, cpp)
    ok = not allow and bool(forbid)
    print(f"tray menu parity guard self-test: allow {'OK' if not allow else allow}, "
          f"forbid {'OK' if forbid else 'FAILED'}")
    return 0 if ok else 1


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        return _self_test()
    if not args.repo:
        parser.error("--repo is required unless --self-test is given")
    root = Path(args.repo)
    errors = check(
        (root / "docs/design/ui-next/index.html").read_text(encoding="utf-8"),
        (root / "docs/design/ui-next/styles.css").read_text(encoding="utf-8"),
        (root / "apps/desktop/resources/styles/fluent_light.qss").read_text(encoding="utf-8"),
        (root / "apps/desktop/resources/styles/fluent_dark.qss").read_text(encoding="utf-8"),
        (root / "apps/desktop/src/widgets/tray_menu.cpp").read_text(encoding="utf-8"),
    )
    if errors:
        for error in errors:
            print(f"ERROR: {error}", file=sys.stderr)
        return 1
    print("UI tray menu parity: clean")
    return 0


if __name__ == "__main__":
    sys.exit(main())
