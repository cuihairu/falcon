#!/usr/bin/env python3
"""SDK-010: public API compatibility rules and regression guard.

Extracts a normalized public API surface (declarations and enum constants)
from installed public headers, stores a checked-in baseline, and rejects any
removal or signature change in later versions. Also syntax-compiles the
historical example programs against an installed prefix alone to prove old
call sites still build with the new SDK.

Usage:
  python3 scripts/verify_sdk_api_compatibility.py --self-test
  python3 scripts/verify_sdk_api_compatibility.py --generate-baseline <repo> \
      --output docs/design/sdk-api-baseline.json
  python3 scripts/verify_sdk_api_compatibility.py --check-baseline <repo> \
      --baseline docs/design/sdk-api-baseline.json
  python3 scripts/verify_sdk_api_compatibility.py --compile-examples <prefix>
  python3 scripts/verify_sdk_api_compatibility.py --compile-examples-from-source <repo>
"""
import argparse
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

BASELINE_VERSION = 1
PUBLIC_HEADER_GLOBS = ("libs/core/include/falcon/*.hpp", "libs/download/include/falcon/*.hpp")
LEGACY_EXAMPLES = ("simple_download.cpp", "test_http_download.cpp", "aria2_style_download.cpp")
DECL_RE = re.compile(
    r"^\s*(?:(?:virtual|static|inline|explicit|constexpr)\s+)*"
    r"[\w:<>,*\s&]+?\s+\w+\s*\([^;{}]*\)\s*(?:const\s*)?(?:noexcept(?:\([^)]*\))?)?\s*;",
    re.M)
ATTR_RE = re.compile(r"\[\[[^\]]*\]\]")
ENUM_RE = re.compile(r"enum\s+class\s+\w+[^{]*\{([^}]*)\}", re.S)
COMMENT_RE = re.compile(r"//[^\n]*|/\*.*?\*/", re.S)


def normalize(text: str) -> str:
    return re.sub(r"\s+", " ", text).strip()


def extract_surface(headers: dict[str, str]) -> dict[str, list[str]]:
    surface: dict[str, list[str]] = {}
    for name, raw in sorted(headers.items()):
        text = ATTR_RE.sub("", COMMENT_RE.sub("", raw))
        items: set[str] = set()
        for m in DECL_RE.finditer(text):
            decl = normalize(m.group(0))
            if decl.startswith(("#", "using ", "typedef ", "friend ")):
                continue
            items.add("decl:" + decl)
        for m in ENUM_RE.finditer(text):
            for line in m.group(1).split(","):
                token = normalize(line.split("=")[0].strip())
                if re.match(r"^[A-Za-z_]\w*$", token):
                    items.add("enum:" + token)
        surface[name] = sorted(items)
    return surface


def check_compatibility(baseline: dict, current: dict[str, list[str]]) -> list[str]:
    errors: list[str] = []
    if baseline.get("schema_version") != BASELINE_VERSION:
        errors.append("unsupported baseline schema_version")
        return errors
    base_surface = baseline.get("surface", {})
    for header, symbols in base_surface.items():
        now = set(current.get(header, []))
        missing = sorted(set(symbols) - now)
        if missing:
            errors.append(f"{header}: removed/changed API symbols: {missing[:5]}")
    return errors


def collect_headers(repo: Path) -> dict[str, str]:
    headers: dict[str, str] = {}
    for pattern in PUBLIC_HEADER_GLOBS:
        for path in sorted(repo.glob(pattern)):
            headers[str(path.relative_to(repo).as_posix())] = path.read_text(
                encoding="utf-8", errors="replace")
    return headers


def compile_examples(repo: Path, prefix: Path) -> list[str]:
    cxx = shutil.which("cl") or shutil.which("g++") or shutil.which("clang++")
    if not cxx:
        return ["no C++ compiler found for legacy example compile check"]
    is_msvc = Path(cxx).name.lower().startswith("cl")
    inc = prefix / "include"
    errors: list[str] = []
    with tempfile.TemporaryDirectory(prefix="falcon-sdk010-") as tmp:
        for name in LEGACY_EXAMPLES:
            src = repo / "examples" / name
            if not src.is_file():
                errors.append(f"missing legacy example: {src}")
                continue
            copied = Path(tmp) / name
            copied.write_text(src.read_text(encoding="utf-8"), encoding="utf-8")
            cmd = ([cxx, "/nologo", "/std:c++17", "/utf-8", "/EHsc", "/Zs",
                    f"/I{inc}", str(copied)] if is_msvc else
                   [cxx, "-std=c++17", "-fsyntax-only", f"-I{inc}", str(copied)])
            result = subprocess.run(cmd, capture_output=True, text=True,
                                    encoding="utf-8", errors="replace")
            if result.returncode != 0:
                errors.append(f"legacy example {name} failed to compile: "
                              f"{result.stdout} {result.stderr}")
    if not errors:
        print(f"SDK-010 legacy examples compile against installed headers: {len(LEGACY_EXAMPLES)}/{len(LEGACY_EXAMPLES)}")
    return errors


def stage_public_headers(repo: Path, dest: Path) -> None:
    """Assemble an install-like include tree from the installed header roots."""
    inc = dest / "include" / "falcon"
    inc.mkdir(parents=True, exist_ok=True)
    for root in sorted(repo.glob("libs/*/include/falcon")):
        for path in sorted(root.rglob("*.hpp")):
            target = inc / path.relative_to(root)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, target)


def compile_examples_from_source(repo: Path) -> list[str]:
    with tempfile.TemporaryDirectory(prefix="falcon-sdk010-stage-") as tmp:
        prefix = Path(tmp)
        stage_public_headers(repo, prefix)
        return compile_examples(repo, prefix)


def self_test() -> int:
    if "decl:void start();" not in extract_surface(
            {"attr.hpp": "[[nodiscard]] void start();"})["attr.hpp"]:
        print("SDK-010 selftest attribute stripping failed", file=sys.stderr)
        return 1
    good = (
        "class Engine { void start(); int count() const; };"
        "enum class Status { Pending, Done };",
        "struct Options { int retries = 3; };",
    )
    surface = extract_surface(dict(enumerate(good)))
    baseline = {"schema_version": BASELINE_VERSION, "surface": surface}
    if check_compatibility(baseline, surface):
        print("SDK-010 selftest allow failed", file=sys.stderr)
        return 1
    added = dict(enumerate(good + (
        "class Engine { void pause(); }; enum class Status { Paused };",)))
    if check_compatibility(baseline, extract_surface(added)):
        print("SDK-010 selftest allow (additive change) failed", file=sys.stderr)
        return 1
    bad = {
        "removed method": dict(enumerate(("class Engine { void start(); };", good[1]))),
        "changed signature": dict(enumerate(("class Engine { void start(int); };", good[1]))),
        "removed enum value": dict(enumerate(("class Engine { void start(); };"
                                              "enum class Status { Pending };", good[1]))),
    }
    errors = 0
    for name, headers in bad.items():
        if not check_compatibility(baseline, extract_surface(headers)):
            print(f"SDK-010 selftest forbid '{name}' not detected", file=sys.stderr)
            errors += 1
    if not errors:
        print("SDK-010 checker self-test: allow 2/2, forbid %d/%d" % (len(bad), len(bad)))
    return errors


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--generate-baseline", type=Path)
    ap.add_argument("--check-baseline", type=Path)
    ap.add_argument("--baseline", type=Path)
    ap.add_argument("--compile-examples", type=Path)
    ap.add_argument("--compile-examples-from-source", type=Path)
    ap.add_argument("--output", type=Path)
    args = ap.parse_args()
    if args.self_test:
        return 1 if self_test() else 0
    failures: list[str] = []
    if args.generate_baseline:
        surface = extract_surface(collect_headers(args.generate_baseline.resolve()))
        payload = json.dumps({"schema_version": BASELINE_VERSION, "surface": surface},
                             ensure_ascii=False, indent=2) + "\n"
        out = args.output.resolve() if args.output else Path("docs/design/sdk-api-baseline.json")
        out.write_text(payload, encoding="utf-8")
        print("SDK-010 baseline written:", out, "headers:", len(surface))
    if args.check_baseline:
        if not args.baseline:
            ap.error("--check-baseline requires --baseline")
        baseline = json.loads(args.baseline.resolve().read_text(encoding="utf-8"))
        failures += check_compatibility(baseline,
                                        extract_surface(collect_headers(args.check_baseline.resolve())))
        if not failures:
            print("SDK-010 API baseline compatibility: clean")
    if args.compile_examples:
        failures += compile_examples(Path(__file__).resolve().parents[1],
                                     args.compile_examples.resolve())
    if args.compile_examples_from_source:
        failures += compile_examples_from_source(
            args.compile_examples_from_source.resolve())
    if not (args.generate_baseline or args.check_baseline or args.compile_examples
            or args.compile_examples_from_source):
        ap.error("specify an action or --self-test")
    for f in failures:
        print("SDK-010:", f, file=sys.stderr)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
