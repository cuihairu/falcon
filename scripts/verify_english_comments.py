#!/usr/bin/env python3
"""Guard that code comments are written in English.

Checks whole files (--files) or added lines in a git diff (--diff-base <ref>)
for CJK characters inside C/C++/Python/CMake/JS/Lua comments. Quoted UI
strings inside comments (for example '标题') are ignored because they refer
to literal Chinese labels rather than prose.

Usage:
  python3 scripts/verify_english_comments.py --repo <root> --files <f1> <f2> ...
  python3 scripts/verify_english_comments.py --repo <root> --diff-base HEAD~1
  python3 scripts/verify_english_comments.py --repo <root> --self-test
"""
from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys

CJK = re.compile(r"[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]")
QUOTED = re.compile(r"'[^']*'|\"[^\"]*\"")
COMMENT_START = re.compile(r"(//|/\*|\*|#|--)")
CODE_SUFFIXES = {".cpp", ".hpp", ".h", ".c", ".cc", ".py", ".cmake", ".js", ".lua",
                 ".txt", ".inc", ".qss"}


def comment_text(line: str, suffix: str) -> str | None:
    """Return the comment portion of a source line, or None if it has none."""
    stripped = line.lstrip()
    if not stripped:
        return None
    if suffix in {".cmake", ".txt"} or stripped.startswith("#"):
        return stripped if stripped.startswith("#") else None
    if suffix == ".lua" and stripped.startswith("--"):
        return stripped[2:]
    if stripped.startswith("//"):
        return stripped[2:]
    if stripped.startswith("*"):
        return stripped[1:]
    if stripped.startswith("/*"):
        return stripped[2:]
    # Inline trailing comment: ignore quotes so URLs/strings are not mistaken for comments.
    in_quote = False
    quote_char = ""
    i = 0
    while i < len(line) - 1:
        ch = line[i]
        if in_quote:
            if ch == "\\":
                i += 2
                continue
            if ch == quote_char:
                in_quote = False
        elif ch in "\"'":
            in_quote = True
            quote_char = ch
        elif ch == "/" and line[i + 1] == "/":
            return line[i + 2:]
        elif ch == "/" and line[i + 1] == "*":
            return line[i + 2:]
        i += 1
    return None


def check_line(line: str, suffix: str) -> bool:
    if suffix not in CODE_SUFFIXES:
        return True
    text = comment_text(line, suffix)
    if text is None:
        return True
    prose = QUOTED.sub("", text)
    return CJK.search(prose) is None


def check_files(repo: pathlib.Path, files: list[str]) -> list[str]:
    violations: list[str] = []
    for rel in files:
        path = repo / rel
        if not path.is_file():
            raise FileNotFoundError(path)
        for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            if not check_line(line, path.suffix):
                violations.append(f"{rel}:{number}: {line.strip()}")
    return violations


def check_diff(repo: pathlib.Path, base: str) -> list[str]:
    diff = subprocess.check_output(
        ["git", "diff", "--unified=0", f"{base}...HEAD", "--", "*.cpp", "*.hpp",
         "*.h", "*.c", "*.cc", "*.py", "*.cmake", "*.js", "*.lua", "*.txt",
         "*.inc", "*.qss"],
        cwd=repo, text=True)
    violations: list[str] = []
    current = ""
    for line in diff.splitlines():
        if line.startswith("+++ b/"):
            current = line[6:]
        elif line.startswith("+") and not line.startswith("+++"):
            content = line[1:]
            if not check_line(content, pathlib.Path(current).suffix):
                violations.append(f"{current} (added): {content.strip()}")
    return violations


def self_test(repo: pathlib.Path, files: list[str]) -> None:
    violations = check_files(repo, files)
    if violations:
        raise AssertionError("allow: baseline files contain Chinese comments:\n" +
                             "\n".join(violations[:20]))
    sample = "// English-only comment with '标题' literal\n"
    assert check_line(sample, ".cpp")
    for bad in ("// 中文注释\n", "/* 中文 */\n", "# 中文注释\n",
                "int x = 1; // 中文行尾\n"):
        suffix = ".cmake" if bad.startswith("#") else ".cpp"
        assert not check_line(bad, suffix), f"forbid: missed {bad.strip()}"
    print(f"English comment guard self-test: allow 1/1, forbid 4/4 OK ({len(files)} files)")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=pathlib.Path,
                        default=pathlib.Path(__file__).resolve().parent.parent)
    parser.add_argument("--files", nargs="*", default=[])
    parser.add_argument("--diff-base")
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--self-test-files", nargs="*", default=[])
    args = parser.parse_args()
    try:
        if args.self_test:
            self_test(args.repo, args.self_test_files or args.files)
            return 0
        violations = check_files(args.repo, args.files) if args.files else []
        if args.diff_base:
            violations += check_diff(args.repo, args.diff_base)
        if violations:
            raise AssertionError("Chinese comments found:\n" + "\n".join(violations[:30]))
        print(f"English comment guard: OK ({len(args.files)} files"
              + (f", diff vs {args.diff_base}" if args.diff_base else "") + ")")
    except (AssertionError, FileNotFoundError, subprocess.CalledProcessError) as exc:
        print(f"English comment guard FAIL: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
