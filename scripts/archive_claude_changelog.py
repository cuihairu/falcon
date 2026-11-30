#!/usr/bin/env python3
"""CLAUDE.md「变更记录」归档工具。

CLAUDE.md 每个会话全文常驻 agent 上下文，而 Claude Code 对单个指令文件的警戒线是
40,000 字符：根目录文件超限 = 每个会话白耗上下文；子目录文件超限 = 只加载前 40k，
排在变更记录后面的正文被整段截掉。所以变更条目不能堆在 CLAUDE.md 里。

迁出：把一份 CLAUDE.md 的「## 变更记录 (Changelog)」条目按月拆进
      changelog/<CLAUDE.md 所在目录>/<YYYY-MM>.md，原段只留指针。
      python3 scripts/archive_claude_changelog.py apps/daemon/CLAUDE.md

自检：仓库内全部 CLAUDE.md 是否都在上限内（提交前 / CI 均可调用）。
      python3 scripts/archive_claude_changelog.py --check

条目 = 「### YYYY-MM-DD - 标题」起到下一个条目标题之间的全部行，逐字搬运；
每个条目都校验落盘后才改写 CLAUDE.md。
"""

from __future__ import annotations

import argparse
import os
import pathlib
import re
import sys
from typing import Optional

LIMIT = 40_000  # 字符警戒线（Claude Code 单文件下限；按 UTF-16 code unit 计，略保守）
WARN = 32_000  # 提醒线：超过就该迁出
ARCHIVE_DIR = "changelog"
HEADING = "## 变更记录 (Changelog)"
POINTER_MARK = "变更条目不再写在本文件里"
ENTRY_RE = re.compile(r"^### (\d{4})-(\d{2})-\d{2} - ")
SKIP_DIRS = {".git", "node_modules", "third_party", "downloads", "vcpkg_installed"}


def char_len(text: str) -> int:
    return len(text.encode("utf-16-le")) // 2


def repo_root() -> pathlib.Path:
    return pathlib.Path(__file__).resolve().parent.parent


def find_claude_md(root: pathlib.Path) -> list[pathlib.Path]:
    found: list[pathlib.Path] = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames if d not in SKIP_DIRS and not d.startswith("build"))
        if "CLAUDE.md" in filenames:
            found.append(pathlib.Path(dirpath) / "CLAUDE.md")
    return found


def split_changelog(text: str) -> Optional[tuple[list[str], list[str], list[str]]]:
    """→ (标题及之前, 变更记录段正文, 下一个二级标题起)；没有该段返回 None。

    段正文 = HEADING 之后到下一个 ``## `` 之前的行；分隔线 ``---`` 属于正文尾部。
    """
    lines = text.split("\n")
    starts = [i for i, line in enumerate(lines) if line.rstrip() == HEADING]
    if len(starts) != 1:
        return None
    s = starts[0]
    e = next((i for i in range(s + 1, len(lines)) if lines[i].startswith("## ")), len(lines))
    return lines[: s + 1], lines[s + 1 : e], lines[e:]


def parse_entries(body: list[str]) -> tuple[list[str], list[tuple[str, list[str]]], list[str]]:
    """→ (段首非条目行, [(YYYY-MM, 条目行)], 段尾装饰行)。

    条目块去掉尾部空行；末条之后与下一个二级标题之间的空行和 ``---`` 分隔线
    不属于任何条目，留在 CLAUDE.md 里不动。
    """
    starts = [i for i, line in enumerate(body) if ENTRY_RE.match(line)]
    if not starts:
        return body, [], []
    entries: list[tuple[str, list[str]]] = []
    for n, a in enumerate(starts):
        b = starts[n + 1] if n + 1 < len(starts) else len(body)
        chunk = body[a:b]
        while chunk and not chunk[-1].strip():
            chunk.pop()
        if n == len(starts) - 1 and chunk[-1].strip() == "---":  # 收尾分隔线不属于条目
            chunk.pop()
            while chunk and not chunk[-1].strip():
                chunk.pop()
        entries.append((body[a][4:11], chunk))
    tail = body[starts[-1] + len(entries[-1][1]) :]
    return body[: starts[0]], entries, tail


def archive_header(scope: str, month: str) -> str:
    where = scope or "根目录"
    up = "../" * (scope.count("/") + 1)
    src = f"{scope}/CLAUDE.md" if scope else "CLAUDE.md"
    return (
        f"# 变更记录归档 · {month}（{where}）\n"
        "\n"
        f"> 自 `{src}`「变更记录 (Changelog)」迁出的条目，正文逐字保留，按原文件先后排列（主段最新在上）。\n"
        f"> 索引与写入约定见 [`changelog/README.md`]({up}README.md)；"
        "条目里提到的「CLAUDE.md 变更记录」「根 CLAUDE.md 同日条目」等均指本归档目录。\n"
        "\n"
    )


def pointer_block(scope: str, entries: list[tuple[str, list[str]]]) -> list[str]:
    where = f"{ARCHIVE_DIR}/{scope}/" if scope else f"{ARCHIVE_DIR}/"
    pattern = f"{where}<YYYY-MM>.md"
    months = sorted({month for month, _ in entries})
    return [
        f"> **{POINTER_MARK}。** CLAUDE.md 每个会话全文常驻上下文，Claude Code 的单文件警戒线是 40,000 字符："
        "根目录文件超限 = 每个会话白耗上下文，子目录文件超限 = 只加载前 40k、排在变更记录后面的正文被截掉。"
        "本段只留指针。",
        ">",
        f"> - **历史条目**（{months[0]} ～ {months[-1]}，共 {len(entries)} 条）已整体迁至 `{where}`，"
        f"按月分文件：`{pattern}`；索引与约定见 `changelog/README.md`。",
        f"> - **新条目**写在当月归档文件**顶部**：`{pattern}`（当月文件不存在则新建，"
        "文件头两行照抄既有月文件）。格式不变：`### YYYY-MM-DD - 标题` + 要点 bullet。",
        '> - **查历史**：`grep -rn "<关键词>" changelog/`，或按大致日期直接读对应月份文件。',
    ]


def verify(text: str, chunks: list[list[str]]) -> None:
    """每个条目逐字在位，且先后顺序与原文件一致。"""
    pos = 0
    for chunk in chunks:
        pos = text.find("\n".join(chunk) + "\n", pos)
        if pos < 0:
            raise SystemExit(f"条目「{chunk[0]}」校验失败")


def migrate(root: pathlib.Path, path: pathlib.Path, dry_run: bool) -> None:
    rel = path.relative_to(root).as_posix()
    text = path.read_text(encoding="utf-8")
    parts = split_changelog(text)
    if parts is None:
        raise SystemExit(f"{rel}: 找不到唯一的「{HEADING}」段")
    head, body, tail = parts
    kept, entries, deco = parse_entries(body)
    if not entries:
        print(f"{rel}: 变更记录段没有条目，无需迁出")
        return
    has_pointer = any(POINTER_MARK in line for line in kept)
    if (any(line.strip() for line in kept) and not has_pointer) or any(
        line.strip() and line.strip() != "---" for line in deco
    ):
        raise SystemExit(f"{rel}: 变更记录段混有非条目内容，需人工处理")

    scope = path.parent.resolve().relative_to(root.resolve()).as_posix()
    scope = "" if scope == "." else scope
    by_month: dict[str, list[list[str]]] = {}
    for month, chunk in entries:
        by_month.setdefault(month, []).append(chunk)

    written: dict[pathlib.Path, str] = {}
    for month, chunks in sorted(by_month.items()):
        target = root / ARCHIVE_DIR / scope / f"{month}.md"
        if target.exists():  # 该月已有归档：新条目插在既有条目之前（最新在上）
            old = target.read_text(encoding="utf-8").split("\n")
            first = next(i for i, line in enumerate(old) if ENTRY_RE.match(line))
            new_text = "\n".join(old[:first] + [line for c in chunks for line in c + [""]] + old[first:])
            note = f"（并入既有文件，置于 {sum(1 for line in old if ENTRY_RE.match(line))} 条之前）"
        else:
            new_text = archive_header(scope, month) + "\n\n".join("\n".join(c) for c in chunks) + "\n"
            note = ""
        verify(new_text, chunks)
        written[target] = new_text
        print(f"  {target.relative_to(root).as_posix()}: {len(chunks)} 条{note}")

    pointer = [line for line in kept if line.strip()] if has_pointer else pointer_block(scope, entries)
    new_body = [""] + pointer + [""] + (["---", ""] if any(line.strip() == "---" for line in deco) else [])
    new_text = "\n".join(head + new_body + tail)

    print(f"{rel}: 迁出 {len(entries)} 条，{char_len(text)} → {char_len(new_text)} 字符")
    if dry_run:
        return
    for target, content in written.items():
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(content, encoding="utf-8")
    path.write_text(new_text, encoding="utf-8")


def check(root: pathlib.Path) -> int:
    failed = False
    for path in find_claude_md(root):
        text = path.read_text(encoding="utf-8")
        size = char_len(text)
        rel = path.relative_to(root).as_posix()
        if size <= WARN:
            state = "ok"
        elif size <= LIMIT:
            state = "WARN  逼近警戒线，考虑迁出"
        else:
            state = "FAIL  超过 40,000 字符警戒线"
        parts = split_changelog(text)
        if parts and any(POINTER_MARK in line for line in parts[1]):
            _, entries, _ = parse_entries(parts[1])
            if entries:
                state = "FAIL  条目写回了已迁出的 CLAUDE.md，重跑迁出"
        failed = failed or state.startswith("FAIL")
        print(f"{size:>7}  {rel:<44} {state}")
    return 1 if failed else 0


def main() -> int:
    parser = argparse.ArgumentParser(description="CLAUDE.md 变更记录归档 / 体积自检")
    parser.add_argument("paths", nargs="*", help="要迁出的 CLAUDE.md 路径")
    parser.add_argument("--check", action="store_true", help="只自检全部 CLAUDE.md 的体积")
    parser.add_argument("--dry-run", action="store_true", help="只打印计划，不写文件")
    args = parser.parse_args()
    root = repo_root()
    if args.check:
        return check(root)
    if not args.paths:
        parser.error("给出要迁出的 CLAUDE.md 路径，或用 --check")
    for item in args.paths:
        migrate(root, pathlib.Path(item).resolve(), args.dry_run)
    return 0


if __name__ == "__main__":
    sys.exit(main())
