#!/usr/bin/env python3
"""DLC-108a: block legacy download virtual calls and wrapper shadow tasks.

Usage:
  python3 scripts/check_legacy_execution_guard.py --repo <repo_root>
  python3 scripts/check_legacy_execution_guard.py <dir_or_file> ...
  python3 scripts/check_legacy_execution_guard.py --self-test
"""
import argparse
import re
import shutil
import sys
import tempfile
from pathlib import Path

PROD_SUBDIRS = [
    "libs/core/src",
    "libs/core/include",
    "libs/protocols/plugins",
    "libs/protocols/src",
    "libs/storage/src",
    "libs/drives/src",
    "libs/common/src",
    "apps/cli/src",
    "apps/daemon/src",
    "apps/desktop/src",
]

SKIP_DIR_NAMES = {"tests", "test", "testing", "third_party"}
TASK_CT_ALLOW_SUFFIXES = (
    "libs/core/src/download_engine.cpp",
    "libs/core/src/task_manager_impl.hpp",
    "libs/core/src/task_manager_persist_helpers.hpp",
)

DL_CALL_RE = re.compile(r"(?:->|\.)\s*download\s*\(")
TASK_MAKE_RE = re.compile(
    r"(?:make_shared|make_unique)\s*<\s*(?:falcon::)?DownloadTask\s*>|\bnew\s+(?:falcon::)?DownloadTask\b")
BRIDGE_RE = re.compile(
    r"legacy_session_bridge|run_legacy_session|make_legacy_provider_session"
    r"|LegacyProviderTransferSession|LegacySessionEventSink")


def should_skip(path: Path) -> bool:
    for part in path.parts:
        if part in SKIP_DIR_NAMES or part.startswith("build"):
            return True
    name = path.name
    return name.endswith("_test.cpp") or name.endswith("_tests.cpp") or name.endswith("_test.cc")


def find_violations(files: list[Path], repo: Path | None = None) -> list[str]:
    failures: list[str] = []
    for p in files:
        if should_skip(p) or not p.is_file():
            continue
        if p.suffix.lower() not in (".cpp", ".cc", ".cxx", ".hpp", ".h", ".hh"):
            continue
        posix = p.as_posix()
        text = p.read_text(encoding="utf-8", errors="ignore")
        for lineno, line in enumerate(text.splitlines(), 1):
            s = line.strip()
            if s.startswith("//") or s.startswith("*") or s.startswith("/*"):
                continue
            if DL_CALL_RE.search(line):
                failures.append(f"{posix}:{lineno}: legacy download call: {s}")
            if TASK_MAKE_RE.search(line):
                allowed = repo is not None and any(
                    posix.endswith(sfx) for sfx in TASK_CT_ALLOW_SUFFIXES)
                if not allowed:
                    failures.append(f"{posix}:{lineno}: shadow DownloadTask creation: {s}")
            if BRIDGE_RE.search(line):
                failures.append(f"{posix}:{lineno}: legacy shadow bridge reference: {s}")
    return failures


def collect_files(targets: list[Path]) -> list[Path]:
    files: list[Path] = []
    for t in targets:
        if t.is_file():
            files.append(t)
        elif t.is_dir():
            for p in t.rglob("*"):
                if p.is_file():
                    files.append(p)
    return files


def run_guard(repo: Path | None = None, extra_paths: list[Path] | None = None) -> list[str]:
    targets: list[Path] = []
    if repo is not None:
        repo = repo.resolve()
        targets.extend(repo / rel for rel in PROD_SUBDIRS)
    if extra_paths:
        targets.extend(extra_paths)
    return find_violations(collect_files(targets), repo=repo)


def self_test() -> int:
    tmp = Path(tempfile.mkdtemp(prefix="falcon-108a-selftest-"))
    try:
        # 反例 1：直接调用旧下载虚表
        f1 = tmp / "neg1" / "plugins" / "wrapper_legacy.cpp"
        f1.parent.mkdir(parents=True, exist_ok=True)
        f1.write_text(
            "#include <falcon/protocol_handler.hpp>\n"
            "void delegate(IProtocolHandler* handler, falcon::DownloadTask::Ptr task, IEventListener* l) {\n"
            "    handler->download(task, l);\n"
            "}\n", encoding="utf-8")
        v1 = run_guard(extra_paths=[tmp / "neg1"])
        assert v1 and any("legacy download call" in x for x in v1), f"negative 1 missed: {v1}"

        # 反例 2：包装器创建影子任务并委托旧执行
        f2 = tmp / "neg2" / "plugins" / "thunder_like.cpp"
        f2.parent.mkdir(parents=True, exist_ok=True)
        f2.write_text(
            "void wrap(DownloadTask::Ptr task, IProtocolHandler* target) {\n"
            "    auto shadow = std::make_shared<DownloadTask>(task->id(), task->url(), task->options());\n"
            "    target->download(shadow, nullptr);\n"
            "}\n", encoding="utf-8")
        v2 = run_guard(extra_paths=[tmp / "neg2"])
        assert v2 and any("shadow DownloadTask" in x for x in v2) and any("legacy download call" in x for x in v2), \
            f"negative 2 missed: {v2}"

        # 反例 3：引用已删除的影子桥接头/符号
        f3 = tmp / "neg3" / "src" / "bridge_user.cpp"
        f3.parent.mkdir(parents=True, exist_ok=True)
        f3.write_text('#include "../plugins/legacy_session_bridge.hpp"\n', encoding="utf-8")
        v3 = run_guard(extra_paths=[tmp / "neg3"])
        assert v3 and any("shadow bridge" in x for x in v3), f"negative 3 missed: {v3}"

        # 正例 A：测试目录与 *_test.cpp 夹具中的旧虚表调用不得误报
        tdir = tmp / "clean" / "tests"
        tdir.mkdir(parents=True, exist_ok=True)
        (tdir / "fixture_test.cpp").write_text(
            "void f(IProtocolHandler* h, falcon::DownloadTask::Ptr t) { h->download(t, nullptr); }\n"
            "auto s = std::make_shared<DownloadTask>(1, \"http://a\", falcon::DownloadOptions{});\n",
            encoding="utf-8")
        (tmp / "clean" / "src").mkdir(parents=True, exist_ok=True)
        (tmp / "clean" / "src" / "mock_test.cpp").write_text(
            "void m(IProtocolHandler* h) { h->download(nullptr, nullptr); }\n", encoding="utf-8")
        vc = run_guard(extra_paths=[tmp / "clean"])
        assert not vc, f"false positive on test fixtures: {vc}"

        # 正例 B：原生会话工厂/会话 run 生产写法通过
        good = tmp / "clean2" / "plugins"
        good.mkdir(parents=True, exist_ok=True)
        (good / "native.cpp").write_text(
            "std::unique_ptr<TransferSession> make(ITransferSessionProvider* p, const TransferSessionParameters& p0) {\n"
            "    return p->create_session(p0);\n"
            "}\n", encoding="utf-8")
        vc2 = run_guard(extra_paths=[tmp / "clean2"])
        assert not vc2, f"false positive on native code: {vc2}"

        print("DLC-108a guard self-test OK: 3 negative controls blocked, test fixtures and native code clean")
        return 0
    except Exception as e:  # noqa: BLE001
        print(f"self-test FAILED: {e}", file=sys.stderr)
        return 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", type=Path, default=None)
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("paths", nargs="*", type=Path)
    args = ap.parse_args()

    if args.self_test:
        return self_test()

    failures = run_guard(repo=args.repo, extra_paths=args.paths or None)
    if failures:
        for f in failures:
            print("FAIL:", f, file=sys.stderr)
        return 1
    print("Legacy execution guard OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
