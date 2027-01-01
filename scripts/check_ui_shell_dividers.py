#!/usr/bin/env python3
"""Guard main-shell dividers and status-bar tint between ui-next and Qt.

Pins the prototype's 1px topbar bottom divider, sidebar right divider and
accent-tinted status bar, plus the WA_StyledBackground attribute required for
plain QWidget subclasses to paint QSS borders/backgrounds on Windows.

Usage:
  python3 scripts/check_ui_shell_dividers.py --repo <root>
  python3 scripts/check_ui_shell_dividers.py --self-test
"""
import argparse
import re
import sys
from pathlib import Path


def _block(text: str, selector: str, newline_brace: bool = False) -> str:
    i = text.find(selector)
    if i < 0:
        return ""
    end = "\n}" if newline_brace else "}"
    j = text.find(end, i)
    return "" if j < 0 else text[i:j]


def _norm(text: str) -> str:
    return re.sub(r"\s+", "", text)


def check(proto_css: str, light_qss: str, dark_qss: str,
          top_bar_cpp: str, sidebar_cpp: str, status_bar_cpp: str) -> list[str]:
    errors: list[str] = []
    proto_expectations = [
        (".topbar {", ["border-bottom: 1px solid var(--divider);"]),
        (".sidebar {", ["border-right: 1px solid var(--divider);"]),
        ("#statusBar {", ["border-top: 1px solid var(--divider);",
                          "background: color-mix(in srgb,var(--accent) 6%,var(--window));"]),
    ]
    for selector, rules in proto_expectations:
        block = _norm(_block(proto_css, selector))
        for rule in rules:
            if _norm(rule) not in block:
                errors.append(f"prototype {selector} missing {rule}")

    qss_expectations = [
        ("#topBar {", ["background-color: {{window}};",
                       "border-bottom: 1px solid {{divider}};"]),
        ("#sideBar {", ["background-color: {{window}};",
                        "border-right: 1px solid {{divider}};"]),
        ("#statusBar {", ["background-color: {{status_bg}};",
                          "border-top: 1px solid {{divider}};"]),
    ]
    for theme_name, qss in (("light", light_qss), ("dark", dark_qss)):
        for selector, rules in qss_expectations:
            block = _norm(_block(qss, selector, newline_brace=True))
            for rule in rules:
                if _norm(rule) not in block:
                    errors.append(f"{theme_name} QSS {selector} missing {rule}")

    for name, source in (("top_bar.cpp", top_bar_cpp),
                         ("sidebar.cpp", sidebar_cpp),
                         ("status_bar.cpp", status_bar_cpp)):
        if "setAttribute(Qt::WA_StyledBackground, true)" not in source:
            errors.append(f"{name} must enable WA_StyledBackground for QSS dividers")
    return errors


def self_test() -> int:
    proto_css = (
        ".topbar {\n  border-bottom: 1px solid var(--divider);\n}\n"
        ".sidebar {\n  border-right: 1px solid var(--divider);\n}\n"
        "#statusBar {\n  border-top: 1px solid var(--divider);\n"
        "  background: color-mix(in srgb, var(--accent) 6%, var(--window));\n}\n"
    )
    qss = (
        "#topBar {\n    background-color: {{window}};\n"
        "    border-bottom: 1px solid {{divider}};\n}\n"
        "#sideBar {\n    background-color: {{window}};\n"
        "    border-right: 1px solid {{divider}};\n}\n"
        "#statusBar {\n    background-color: {{status_bg}};\n"
        "    border-top: 1px solid {{divider}};\n}\n"
    )
    cpp = "setAttribute(Qt::WA_StyledBackground, true);\n"
    if check(proto_css, qss, qss, cpp, cpp, cpp):
        print("shell dividers guard self-test: allow OK", file=sys.stderr)
        return 1
    bad_qss = qss.replace("border-bottom: 1px solid {{divider}};",
                          "border-bottom: 1px solid {{card}};")
    if not check(proto_css, bad_qss, qss, cpp, cpp, cpp):
        print("shell dividers guard self-test: forbid FAILED", file=sys.stderr)
        return 1
    bad_cpp = cpp.replace("WA_StyledBackground", "WA_OpaquePaintEvent")
    if not check(proto_css, qss, qss, bad_cpp, cpp, cpp):
        print("shell dividers guard self-test: forbid attribute FAILED", file=sys.stderr)
        return 1
    print("shell dividers guard self-test: allow OK, forbid OK")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", help="repository root")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    if not args.repo:
        parser.error("--repo is required unless --self-test is passed")
    root = Path(args.repo)
    read = lambda rel: (root / rel).read_text(encoding="utf-8")
    errors = check(
        read("docs/design/ui-next/styles.css"),
        read("apps/desktop/resources/styles/fluent_light.qss"),
        read("apps/desktop/resources/styles/fluent_dark.qss"),
        read("apps/desktop/src/widgets/top_bar.cpp"),
        read("apps/desktop/src/navigation/sidebar.cpp"),
        read("apps/desktop/src/widgets/status_bar.cpp"),
    )
    if errors:
        for error in errors:
            print(f"ERROR: {error}")
        return 1
    print("UI shell dividers: clean")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
