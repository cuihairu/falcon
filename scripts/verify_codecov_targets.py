#!/usr/bin/env python3
"""Guard Codecov coverage floors for core/SDK and other first-party code.

The project policy requires line coverage of at least 98% for core libraries
and the SDK (libs/**) and at least 80% for all other first-party code (apps/**).
This check pins those floors in codecov.yml (flags, project/patch statuses and
per-component statuses), in the CI gcovr --fail-under-line gate, and in the
developer notes so a future config edit cannot silently relax the threshold.

Usage:
  python3 scripts/verify_codecov_targets.py --repo <root>
  python3 scripts/verify_codecov_targets.py --self-test
"""
import argparse
import re
import sys
from pathlib import Path

CORE_FLOOR = 98
OTHER_FLOOR = 80


def yaml_block(text: str, key: str, indent: int) -> str:
    """Return the indented block immediately following a YAML key."""
    pattern = re.compile(rf"^ {{0,{indent}}}{re.escape(key)}:\s*$", re.M)
    hit = pattern.search(text)
    if not hit:
        return ""
    lines = text[hit.end():].splitlines()
    out: list[str] = []
    base = None
    for line in lines:
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        spaces = len(line) - len(line.lstrip(" "))
        if base is None:
            if spaces <= indent:
                break
            base = spaces
        elif spaces < base:
            break
        out.append(line)
    return "\n".join(out)


def workflow_step(text: str, name: str) -> str:
    """Return the body of a GitHub Actions step with the given name."""
    marker = f"- name: {name}\n"
    start = text.find(marker)
    if start < 0:
        return ""
    rest = text[start + len(marker):]
    next_step = re.search(r"^      - name: ", rest, re.M)
    return rest[:next_step.start()] if next_step else rest


def check(codecov: str, workflow: str, claude_md: str) -> list[str]:
    errors: list[str] = []
    status = yaml_block(codecov, "status", 2)
    project = yaml_block(status, "project", 4)
    patch = yaml_block(status, "patch", 4)
    for section_name, section in (("project", project), ("patch", patch)):
        for name, floor in (("default", OTHER_FLOOR),
                            ("core-sdk", CORE_FLOOR),
                            ("other", OTHER_FLOOR)):
            block = yaml_block(section, name, 6)
            if not block:
                errors.append(f"codecov.yml status.{section_name}.{name} is missing")
                continue
            if f"target: {floor}%" not in block:
                errors.append(f"codecov.yml status.{section_name}.{name} must target {floor}%")
            if "threshold: 0%" not in block:
                errors.append(f"codecov.yml status.{section_name}.{name} must use threshold 0%")

    flags = yaml_block(codecov, "flags", 0)
    for flag, path in (("core-sdk", "libs/**"), ("other", "apps/**")):
        block = yaml_block(flags, flag, 2)
        if f'- "{path}"' not in block:
            errors.append(f"codecov.yml flags.{flag} must cover {path}")

    comps = yaml_block(yaml_block(codecov, "component_management", 0),
                       "individual_components", 2)
    found_libs = 0
    for item in re.split(r"(?=^    - component_id:)", comps, flags=re.M):
        if "- component_id:" not in item:
            continue
        paths = re.findall(r'- "([^"]+)"', item.split("statuses:")[0])
        target = re.search(r"target: (\d+)%", item.split("statuses:")[-1])
        if not target:
            errors.append("codecov.yml component is missing a statuses target")
            continue
        if any(p.startswith("libs/") for p in paths):
            found_libs += 1
            if int(target.group(1)) != CORE_FLOOR:
                errors.append(f"codecov.yml libs component must target {CORE_FLOOR}%")
        elif any(p.startswith("apps/") for p in paths):
            if int(target.group(1)) != OTHER_FLOOR:
                errors.append(f"codecov.yml apps component must target {OTHER_FLOOR}%")
    if found_libs < 10:
        errors.append(f"codecov.yml must list all libs components (found {found_libs})")

    gen = workflow_step(workflow, "Generate coverage (gcovr)")
    if "if: always()" not in gen:
        errors.append("CI coverage generation must run with if: always() so XML reports are emitted for gap analysis")
    core_cmd = gen.split("gcovr ")[1].split("gcovr ")[0] if gen.count("gcovr ") >= 2 else ""
    other_cmd = gen.split("gcovr ")[-1] if gen.count("gcovr ") >= 2 else ""
    if "--filter '../libs/'" not in core_cmd or f"--fail-under-line {CORE_FLOOR}" not in core_cmd:
        errors.append(f"CI core/SDK gcovr must filter ../libs/ and fail under {CORE_FLOOR}%")
    if "--fail-under-line " not in other_cmd or f"--fail-under-line {OTHER_FLOOR}" not in other_cmd:
        errors.append(f"CI other gcovr must fail under {OTHER_FLOOR}%")
    if "--filter '../apps/daemon/'" not in other_cmd:
        errors.append("CI other gcovr must cover apps/daemon")
    if "-DFALCON_ENABLE_MEDIA=ON" not in workflow:
        errors.append("CI coverage configure must enable FALCON_ENABLE_MEDIA=ON for libs/media")
    for flag in ("core-sdk", "other"):
        upload = workflow_step(workflow, f"Upload {flag} coverage to Codecov")
        if f"flags: {flag}" not in upload:
            errors.append(f"CI must upload a Codecov report with flags: {flag}")
        if "disable_search: true" not in upload:
            errors.append("CI Codecov upload must set disable_search: true to avoid raw .gcov dilution")

    if f"{CORE_FLOOR}%" not in claude_md or f"{OTHER_FLOOR}%" not in claude_md:
        errors.append("CLAUDE.md must document the 98% / 80% coverage policy")
    return errors


def self_test() -> None:
    """Validate threshold parsing and rejection of relaxed configurations."""
    sample = (
        "coverage:\n"
        "  status:\n"
        "    project:\n"
        "      default:\n"
        "        target: 80%\n"
        "        threshold: 0%\n"
        "      core-sdk:\n"
        "        target: 98%\n"
        "        threshold: 0%\n"
        "      other:\n"
        "        target: 80%\n"
        "        threshold: 0%\n"
        "    patch:\n"
        "      default:\n"
        "        target: 80%\n"
        "        threshold: 0%\n"
        "      core-sdk:\n"
        "        target: 98%\n"
        "        threshold: 0%\n"
        "      other:\n"
        "        target: 80%\n"
        "        threshold: 0%\n"
        "flags:\n"
        "  core-sdk:\n"
        "    paths:\n"
        "      - \"libs/**\"\n"
        "  other:\n"
        "    paths:\n"
        "      - \"apps/**\"\n"
        "component_management:\n"
        "  individual_components:\n"
        + "".join(
            f"    - component_id: m{i}\n"
            f"      paths:\n"
            f"        - \"libs/m{i}/**\"\n"
            f"      statuses:\n"
            f"        - type: project\n"
            f"          target: 98%\n"
            f"          threshold: 0%\n"
            for i in range(10)
        )
        + "    - component_id: apps\n"
        "      paths:\n"
        "        - \"apps/daemon/**\"\n"
        "      statuses:\n"
        "        - type: project\n"
        "          target: 80%\n"
        "          threshold: 0%\n"
    )
    wf = (
        "      - name: Configure CMake\n"
        "        run: cmake -DFALCON_ENABLE_MEDIA=ON -S .\n"
        "      - name: Generate coverage (gcovr)\n"
        "        if: always()\n"
        "        run: |\n"
        "          gcovr --filter '../libs/' --fail-under-line 98 -o core.xml\n"
        "          gcovr --filter '../apps/daemon/' --fail-under-line 80 -o other.xml\n"
        "      - name: Upload core-sdk coverage to Codecov\n"
        "        with:\n"
        "          flags: core-sdk\n"
        "          disable_search: true\n"
        "      - name: Upload other coverage to Codecov\n"
        "        with:\n"
        "          flags: other\n"
        "          disable_search: true\n"
    )
    assert not check(sample, wf, "core 98%, other 80%")
    assert check(sample, wf.replace("disable_search: true", "disable_search: false"),
                 "core 98%, other 80%")
    assert check(sample.replace("target: 98%", "target: 97%"), wf,
                 "core 98%, other 80%")
    assert check(sample, wf.replace("--fail-under-line 98", "--fail-under-line 90"),
                 "core 98%, other 80%")
    print("verify_codecov_targets.py self-test: PASS")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args(argv)
    if args.self_test:
        self_test()
        return 0
    if not args.repo:
        parser.error("specify --repo <root> or --self-test")
    root = args.repo.resolve()
    errors = check(
        (root / "codecov.yml").read_text(encoding="utf-8"),
        (root / ".github/workflows/cmake-multi-platform.yml").read_text(encoding="utf-8"),
        (root / "CLAUDE.md").read_text(encoding="utf-8"),
    )
    if errors:
        for err in errors:
            print("ERROR:", err)
        return 1
    print("Codecov coverage floors: clean (core/SDK >= 98%, other >= 80%)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
