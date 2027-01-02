#!/usr/bin/env python3
"""Guard Codecov coverage floors for core/SDK and other first-party code.

The project policy requires line coverage of at least 98% for the core SDK
(libs/common, libs/connects, libs/core, libs/download, libs/scheduler) and at
least 80% for all other first-party code (plugins, task_files and apps/**).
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
    for flag in ("core-sdk", "other"):
        block = yaml_block(flags, flag, 2)
        if "carryforward: false" not in block:
            errors.append(f"codecov.yml flags.{flag} must set carryforward: false")
        if "paths:" in block:
            errors.append(
                f"codecov.yml flags.{flag} must not set paths; Codecov injects "
                "uncompiled repo files as 0% when flag paths are expanded"
            )

    cm = yaml_block(codecov, "component_management", 0)
    if "statuses:" in cm:
        errors.append(
            "codecov.yml component_management must not post component statuses; "
            "they inject declaration-only headers and CMake files as 0%"
        )
    comps = yaml_block(cm, "individual_components", 2)
    found_libs = 0
    for item in re.split(r"(?=^    - component_id:)", comps, flags=re.M):
        if "- component_id:" not in item:
            continue
        paths = re.findall(r'- "([^"]+)"', item)
        if any(p.startswith("libs/") for p in paths):
            found_libs += 1
    if found_libs < 10:
        errors.append(f"codecov.yml must list all libs components (found {found_libs})")

    gen = workflow_step(workflow, "Generate coverage (gcovr)")
    if "if: always()" not in gen:
        errors.append("CI coverage generation must run with if: always() so XML reports are emitted for gap analysis")
    if "set +e" not in gen:
        errors.append("CI coverage generation must run both gcovr reports even when the core floor fails")
    core_cmd = gen.split("gcovr ")[1].split("gcovr ")[0] if gen.count("gcovr ") >= 2 else ""
    other_cmd = gen.split("gcovr ")[-1] if gen.count("gcovr ") >= 2 else ""
    core_filters = ("../libs/common/", "../libs/connects/", "../libs/core/",
                    "../libs/download/", "../libs/scheduler/")
    for path in core_filters:
        if f"--filter '{path}'" not in core_cmd:
            errors.append(f"CI core/SDK gcovr must filter {path}")
    if f"--fail-under-line {CORE_FLOOR}" not in core_cmd:
        errors.append(f"CI core/SDK gcovr must fail under {CORE_FLOOR}%")
    if "--merge-lines" not in core_cmd:
        errors.append(
            "CI core/SDK gcovr must pass --merge-lines so template/inline "
            "function instances share one line entry per source line"
        )
    if "--filter '../libs/'" in core_cmd:
        errors.append("CI core/SDK gcovr must not include optional plugins via ../libs/")
    other_filters = ("../libs/drives/", "../libs/media/", "../libs/protocols/",
                     "../libs/storage/", "../libs/task_files/", "../apps/daemon/")
    for path in other_filters:
        if f"--filter '{path}'" not in other_cmd:
            errors.append(f"CI other gcovr must cover {path}")
    if f"--fail-under-line {OTHER_FLOOR}" not in other_cmd:
        errors.append(f"CI other gcovr must fail under {OTHER_FLOOR}%")
    if "--merge-lines" not in other_cmd:
        errors.append("CI other gcovr must pass --merge-lines")
    if "-DFALCON_ENABLE_MEDIA=ON" not in workflow:
        errors.append("CI coverage configure must enable FALCON_ENABLE_MEDIA=ON for libs/media")
    normalize = workflow_step(workflow, "Normalize Cobertura reports for Codecov")
    if "strip_cobertura_branches.py" not in normalize:
        errors.append(
            "CI must strip Cobertura branch attributes before upload; Codecov "
            "counts partial-branch lines as uncovered and dilutes line coverage"
        )
    for flag in ("core-sdk", "other"):
        upload = workflow_step(workflow, f"Upload {flag} coverage to Codecov")
        if f"flags: {flag}" not in upload:
            errors.append(f"CI must upload a Codecov report with flags: {flag}")
        if "disable_search: true" not in upload:
            errors.append("CI Codecov upload must set disable_search: true to avoid raw .gcov dilution")
        if f"coverage-{flag}-codecov.xml" not in upload:
            errors.append(f"CI must upload the normalized line-only coverage-{flag}-codecov.xml")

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
        "    carryforward: false\n"
        "  other:\n"
        "    carryforward: false\n"
        "component_management:\n"
        "  default_rules: {}\n"
        "  individual_components:\n"
        + "".join(
            f"    - component_id: m{i}\n"
            f"      paths:\n"
            f"        - \"libs/m{i}/**\"\n"
            for i in range(10)
        )
        + "    - component_id: apps\n"
        "      paths:\n"
        "        - \"apps/daemon/**\"\n"
    )
    wf = (
        "      - name: Configure CMake\n"
        "        run: cmake -DFALCON_ENABLE_MEDIA=ON -S .\n"
        "      - name: Generate coverage (gcovr)\n"
        "        if: always()\n"
        "        run: |\n"
        "          set +e\n"
        "          gcovr --filter '../libs/common/' --filter '../libs/connects/'"
        " --filter '../libs/core/' --filter '../libs/download/'"
        " --filter '../libs/scheduler/' --merge-lines --fail-under-line 98 -o core.xml\n"
        "          gcovr --filter '../libs/drives/' --filter '../libs/media/'"
        " --filter '../libs/protocols/' --filter '../libs/storage/'"
        " --filter '../libs/task_files/' --filter '../apps/daemon/'"
        " --merge-lines --fail-under-line 80 -o other.xml\n"
        "      - name: Normalize Cobertura reports for Codecov\n"
        "        run: python3 scripts/strip_cobertura_branches.py core.xml core-codecov.xml\n"
        "      - name: Upload core-sdk coverage to Codecov\n"
        "        with:\n"
        "          files: coverage-core-sdk-codecov.xml\n"
        "          flags: core-sdk\n"
        "          disable_search: true\n"
        "      - name: Upload other coverage to Codecov\n"
        "        with:\n"
        "          files: coverage-other-codecov.xml\n"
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
    assert check(sample, wf.replace("--filter '../libs/core/'", "--filter '../libs/'"),
                 "core 98%, other 80%")
    assert check(sample, wf.replace("--filter '../libs/protocols/'", ""),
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
