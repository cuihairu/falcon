#!/usr/bin/env python3
"""UI-RD-003: proto/ui-next <-> Qt sidebar navigation parity guard.

Verifies that "发现与空间" exposes "资源搜索" (discovery) and "资源嗅探"
(sniff) as sibling second-level entries in both the HTML prototype and the Qt
sidebar, with matching labels/icons/routes, no leftover "资源发现" middle
layer, preserved "公开资源与用户" / "管理资源站" entries, and keyboard
navigation + narrow-window (existing responsive layout) support.

Usage:
  python3 scripts/check_ui_rd003_navigation_parity.py --repo <root>
  python3 scripts/check_ui_rd003_navigation_parity.py --self-test
"""
import argparse
import re
import sys
from pathlib import Path

EXPECTED_NAV = [
    ("discovery", "资源搜索", "Id::Search", "i-search", "&SideBar::discoveryClicked"),
    ("sniff", "资源嗅探", "Id::Compass", "i-compass", None),
    ("cloud", "云盘空间", "Id::Cloud", "i-cloud", "&SideBar::cloudClicked"),
]

SNIFF_IDS = [
    "sniffSourceFilter", "sniffTypeFilter", "sniffMinSize", "sniffMaxSize",
    "sniffTable", "sniffStatus", "sniffOpenButton", "sniffRetryButton",
    "sniffRemoveButton", "sniffClearButton",
]

QT_NAV_ITEM_RE = re.compile(
    r'add_item\s*\(\s*space\s*,\s*"([^"]+)"\s*,\s*tr\("([^"]+)"\)\s*,\s*'
    r'(Id::[A-Za-z0-9_]+)\s*(?:,\s*(&SideBar::[A-Za-z0-9_]+))?\s*\)')
PROTO_NAV_ITEM_RE = re.compile(
    r'<div\s+class="nav-item"[^>]*data-screen="([^"]+)"[^>]*>'
    r'.*?<use\s+href="#(i-[a-z0-9-]+)"\s*/>'
    r'</svg>([^<]+)</div>', re.S)
SECTION_RE = re.compile(
    r'<section\s+class="screen"\s+data-screen="([^"]+)"[^>]*>(.*?)</section>', re.S)


def _extract_between(text: str, start: str, end: str) -> str:
    i = text.find(start)
    if i < 0:
        return ""
    rest = text[i + len(start):]
    j = rest.find(end)
    return rest if j < 0 else rest[:j]


def check_files(sidebar_cpp: str, pages_cpp: str, discovery_cpp: str,
                index_html: str, app_js: str) -> list[str]:
    errors: list[str] = []

    # 1. Qt sidebar: sibling items in the "space" group.
    space_block = _extract_between(
        sidebar_cpp, 'add_section("space", tr("发现与空间")',
        'device_group_ = add_section(')
    if not space_block:
        errors.append("Qt sidebar missing '发现与空间' section")
    else:
        qt_items = [(m.group(1), m.group(2), m.group(3), m.group(4))
                    for m in QT_NAV_ITEM_RE.finditer(space_block)]
        expected_qt = [(e[0], e[1], e[2], e[4]) for e in EXPECTED_NAV]
        if qt_items != expected_qt:
            errors.append(f"Qt sidebar space items mismatch: {qt_items} != {expected_qt}")
        if "资源发现" in space_block:
            errors.append("Qt sidebar still contains legacy '资源发现' item")

    # 2. Prototype sidebar: same sibling items, icons and labels.
    proto_space = _extract_between(
        index_html, '<details class="nav-group" data-group="space">', '</details>')
    if not proto_space:
        errors.append("prototype missing data-group='space'")
    else:
        proto_items = [(m.group(1), m.group(3).strip(), m.group(2))
                       for m in PROTO_NAV_ITEM_RE.finditer(proto_space)]
        expected_proto = [(e[0], e[1], e[3]) for e in EXPECTED_NAV]
        if proto_items != expected_proto:
            errors.append(f"prototype space items mismatch: {proto_items} != {expected_proto}")
        if "资源发现" in proto_space:
            errors.append("prototype sidebar still contains legacy '资源发现' item")

    # 3. Cross-check labels and icons between proto and Qt.
    if space_block and proto_space:
        for key, label, qt_icon, proto_icon, _ in EXPECTED_NAV:
            if f'add_item(space, "{key}", tr("{label}"), {qt_icon}' not in space_block:
                errors.append(f"Qt nav {key} label/icon mismatch")
            if (f'data-screen="{key}"' not in proto_space
                    or f'href="#{proto_icon}"' not in proto_space
                    or label not in proto_space):
                errors.append(f"prototype nav {key} label/icon mismatch")

    # 4. No leftover "资源发现" middle layer or third-level screen.
    if "<h1>资源发现</h1>" in index_html or ">资源发现<" in index_html:
        errors.append("prototype still has '资源发现' title/middle layer")
    if 'data-screen="sniff"' not in index_html:
        errors.append("prototype missing sniff screen")
    screens = [m.group(1) for m in SECTION_RE.finditer(index_html)]
    if "discovery" in screens and "sniff" in screens:
        if screens.index("sniff") != screens.index("discovery") + 1:
            errors.append("prototype sniff screen must follow discovery screen")

    # 5. Old discovery route defaults to 资源搜索 with both entry buttons kept.
    sections = {m.group(1): m.group(2) for m in SECTION_RE.finditer(index_html)}
    discovery = sections.get("discovery", "")
    if "<h1>资源搜索</h1>" not in discovery:
        errors.append("discovery screen title must be '资源搜索'")
    if 'data-go="catalog"' not in discovery or "公开资源与用户" not in discovery:
        errors.append("discovery screen lost '公开资源与用户' entry")
    if ('data-go="settings" data-anchor="engines"' not in discovery
            or "管理资源站" not in discovery):
        errors.append("discovery screen lost '管理资源站' entry")

    # 6. Sniff screen uses the same filter/table/action contract as Qt.
    sniff = sections.get("sniff", "")
    if "<h1>资源嗅探</h1>" not in sniff:
        errors.append("sniff screen title must be '资源嗅探'")
    for ident in SNIFF_IDS:
        if f'id="{ident}"' not in sniff:
            errors.append(f"sniff screen missing control #{ident}")

    # 7. app.js: legacy aliases, keyboard navigation and sniff interaction.
    if 'NAV_ALIAS = { "catalog":"discovery", "resource":"discovery"' not in app_js:
        errors.append("app.js must alias catalog/resource to discovery (资源搜索)")
    for needle in ("e.key === 'Enter' || e.key === ' '",
                   'e.key !== "ArrowLeft" && e.key !== "ArrowRight"',
                   "setupSniff"):
        if needle not in app_js:
            errors.append(f"app.js missing keyboard/sniff support: {needle}")

    # 8. Qt routes: discovery and sniff both addressable by route key.
    if 'discovery_page_->setProperty("route", "discovery")' not in pages_cpp:
        errors.append("Qt discovery_page_ missing route property 'discovery'")
    if 'setProperty("route", QStringLiteral("sniff"))' not in discovery_cpp:
        errors.append("Qt SniffResourcesPage missing route property 'sniff'")

    return errors


def repo_check(repo: Path) -> list[str]:
    paths = {
        "sidebar_cpp": repo / "apps/desktop/src/navigation/sidebar.cpp",
        "pages_cpp": repo / "apps/desktop/src/main_window_pages.cpp",
        "discovery_cpp": repo / "apps/desktop/src/pages/discovery_page.cpp",
        "index_html": repo / "docs/design/ui-next/index.html",
        "app_js": repo / "docs/design/ui-next/app.js",
    }
    for name, path in paths.items():
        if not path.is_file():
            return [f"missing {path}"]
    return check_files(**{name: path.read_text(encoding="utf-8")
                          for name, path in paths.items()})


SELF_TEST_GOOD = {
    "sidebar_cpp": '''
    auto* space = add_section("space", tr("发现与空间"), false);
    add_item(space, "discovery", tr("资源搜索"), Id::Search, &SideBar::discoveryClicked);
    add_item(space, "sniff", tr("资源嗅探"), Id::Compass);
    add_item(space, "cloud", tr("云盘空间"), Id::Cloud, &SideBar::cloudClicked);

    device_group_ = add_section("devices", tr("设备与节点"), false);
    ''',
    "pages_cpp": 'discovery_page_->setProperty("route", "discovery");\n',
    "discovery_cpp": 'setProperty("route", QStringLiteral("sniff"));\n',
    "index_html": '''
      <details class="nav-group" data-group="space">
        <summary class="g-title">发现与空间</summary>
        <div class="nav-item" data-screen="discovery"><svg class="ico"><use href="#i-search"/></svg>资源搜索</div>
        <div class="nav-item" data-screen="sniff"><svg class="ico"><use href="#i-compass"/></svg>资源嗅探</div>
        <div class="nav-item" data-screen="cloud"><svg class="ico"><use href="#i-cloud"/></svg>云盘空间</div>
      </details>
      <section class="screen" data-screen="discovery">
        <h1>资源搜索</h1>
        <button data-go="catalog">公开资源与用户</button>
        <button data-go="settings" data-anchor="engines">管理资源站</button>
      </section>
      <section class="screen" data-screen="sniff">
        <h1>资源嗅探</h1>
        ''' + "\n".join(f'<div id="{i}"></div>' for i in SNIFF_IDS) + '''
      </section>
      ''',
    "app_js": '''
    var NAV_ALIAS = { "catalog":"discovery", "resource":"discovery", "download-table": "download-card" };
    item.onkeydown = e => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); item.click(); } };
    if (e.key !== "ArrowLeft" && e.key !== "ArrowRight") return;
    (function setupSniff() {})();
    ''',
}

SELF_TEST_BAD = {
    "legacy-middle-layer": ("index_html", lambda s: s.replace(
        '<h1>资源搜索</h1>', '<h1>资源发现</h1>').replace(
        '<div class="nav-item" data-screen="sniff"><svg class="ico"><use href="#i-compass"/></svg>资源嗅探</div>', '')),
    "wrong-qt-icon": ("sidebar_cpp", lambda s: s.replace(
        'add_item(space, "sniff", tr("资源嗅探"), Id::Compass);',
        'add_item(space, "sniff", tr("资源嗅探"), Id::Search);')),
    "lost-engines-entry": ("index_html", lambda s: s.replace(
        '<button data-go="settings" data-anchor="engines">管理资源站</button>', '')),
    "no-keyboard-nav": ("app_js", lambda s: s.replace(
        "e.key !== \"ArrowLeft\" && e.key !== \"ArrowRight\"", "false")),
    "missing-qt-route": ("pages_cpp", lambda s: s.replace(
        'discovery_page_->setProperty("route", "discovery");', '')),
}


def self_test() -> int:
    base = check_files(**SELF_TEST_GOOD)
    if base:
        print("UI-RD-003 selftest allow failed:", base, file=sys.stderr)
        return 1
    errors = 0
    for name, (field, mutate) in SELF_TEST_BAD.items():
        payload = dict(SELF_TEST_GOOD)
        payload[field] = mutate(payload[field])
        found = check_files(**payload)
        if not found:
            print(f"UI-RD-003 selftest forbid '{name}' not detected", file=sys.stderr)
            errors += 1
    if not errors:
        print("UI-RD-003 checker self-test: allow 1/1, forbid %d/%d" %
              (len(SELF_TEST_BAD), len(SELF_TEST_BAD)))
    return errors


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", type=Path)
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    if args.self_test:
        return 1 if self_test() else 0
    if not args.repo:
        ap.error("specify --repo or --self-test")
    failures = repo_check(args.repo.resolve())
    for f in failures:
        print("UI-RD-003:", f, file=sys.stderr)
    if not failures:
        print("UI-RD-003 navigation parity: clean")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
