#!/usr/bin/env python3
"""DLC-039 static guard: no legacy download virtual calls or shadow tasks in production."""
import re
import sys
from pathlib import Path

PROD_DIRS = [
    "libs/core/src", "libs/core/include",
    "libs/protocols/plugins", "libs/protocols/src",
    "libs/storage/src", "libs/drives/src", "libs/common/src",
    "apps/cli/src", "apps/daemon/src",
]
# 允许的普通 DownloadTask 任务构造点（非影子委托任务）
ALLOWED_TASK_CONSTRUCT = {
    ("libs/core/src/download_engine.cpp",),
}


def main() -> int:
    repo = Path(sys.argv[1]).resolve()
    call_re = re.compile(r"(?:->|\.)\s*download\s*\(")
    mk_re = re.compile(r"(?:make_shared|make_unique)\s*<\s*(?:falcon::)?DownloadTask\s*>")
    failures = []
    for rel in PROD_DIRS:
        root = repo / rel
        if not root.exists():
            continue
        for p in root.rglob("*"):
            if p.suffix.lower() not in (".cpp", ".hpp", ".h", ".cc"):
                continue
            rel_str = p.relative_to(repo).as_posix()
            for lineno, line in enumerate(p.read_text(encoding="utf-8", errors="ignore").splitlines(), 1):
                s = line.strip()
                if s.startswith("//") or s.startswith("*") or s.startswith("/*"):
                    continue
                if call_re.search(line):
                    # 排除同名非 IProtocolHandler 方法：生产非测试目录目前应为 0 调用
                    failures.append(f"{rel_str}:{lineno}: legacy .download( call: {s}")
                if mk_re.search(line):
                    if rel_str.startswith("libs/core/src/"):
                        # core 内仅允许任务管理/引擎自身创建主任务对象
                        continue
                    failures.append(f"{rel_str}:{lineno}: shadow DownloadTask construction: {s}")

    if failures:
        for f in failures:
            print("FAIL:", f, file=sys.stderr)
        return 1
    print("DLC-039 static guard OK: 0 legacy download calls, 0 shadow tasks outside core task creation")
    return 0


if __name__ == "__main__":
    sys.exit(main())
