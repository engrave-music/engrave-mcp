#!/usr/bin/env python3
"""Validate the pinned engine checkout and Bazel build inputs.

Usage:
    python scripts/check_build_inputs.py [--check] [--engine-source PATH]
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

from engrave_mcp_testing.version import read_host_version

SHARED_BAZEL_DEPS = (
    "bazel_skylib",
    "platforms",
    "rules_cc",
    "xclang",
    "loia",
    "cairo",
    "fluidsynth",
    "freetype",
    "gtest",
    "harfbuzz",
    "stb_vorbis",
    "zlib",
)
_BAZEL_DEP_RE = re.compile(r'bazel_dep\(\s*name\s*=\s*"([^"]+)"\s*,\s*version\s*=\s*"([^"]+)"\s*\)')


def _parse_bazel_deps(text: str) -> dict[str, str]:
    return {name: version for name, version in _BAZEL_DEP_RE.findall(text)}


def validate(project_root: Path, source_root: Path) -> list[str]:
    errors: list[str] = []

    required_files = {
        "host MODULE.bazel": project_root / "MODULE.bazel",
        "host BUILD.bazel": project_root / "BUILD.bazel",
        "host .bazelversion": project_root / ".bazelversion",
        "host version header": project_root / "engrave_mcp" / "version.h",
        "host windows manifest": project_root / "engrave_mcp" / "utf8.manifest",
        "host pixi manifest": project_root / "pixi.toml",
        "tool schema source": project_root / "engrave_mcp" / "tools.json",
        "engine version file": source_root / "version.cmake",
        "engine MODULE.bazel": source_root / "MODULE.bazel",
        "engine BUILD.bazel": source_root / "BUILD.bazel",
        "engine .bazelversion": source_root / ".bazelversion",
        "engine bazel defs": source_root / "bazel" / "defs.bzl",
        "engine bazel deps": source_root / "bazel" / "deps.bzl",
        "host bazelrc": project_root / "bazel" / "engrave_mcp.bazelrc",
        "engine bazelrc": source_root / "bazel" / "engrave.bazelrc",
    }
    for label, path in required_files.items():
        if not path.is_file():
            errors.append(f"missing {label}: {path}")

    win_sdk_re = re.compile(r"xclang\.windows_sdk\(\s*accept_license\s*=\s*True\s*\)")
    host_mod = project_root / "MODULE.bazel"
    eng_mod = source_root / "MODULE.bazel"
    if host_mod.is_file() and eng_mod.is_file():
        host_text = host_mod.read_text(encoding="utf-8")
        eng_text = eng_mod.read_text(encoding="utf-8")
        host_deps = _parse_bazel_deps(host_text)
        eng_deps = _parse_bazel_deps(eng_text)
        for dep in SHARED_BAZEL_DEPS:
            hv = host_deps.get(dep)
            ev = eng_deps.get(dep)
            if not hv or not ev:
                errors.append(f"missing {dep} bazel_dep pin in host or engine MODULE.bazel")
            elif hv != ev:
                errors.append(f"{dep} version mismatch: host {hv!r} != engine {ev!r}")
        if not win_sdk_re.search(host_text):
            errors.append("missing xclang.windows_sdk(accept_license = True) in host MODULE.bazel")
        if not win_sdk_re.search(eng_text):
            errors.append("missing xclang.windows_sdk(accept_license = True) in engine MODULE.bazel")

    expected_rc_flags = (
        "--registry=https://raw.githubusercontent.com/engrave-music/bazel-registry/main",
        "--platforms=@xclang//platforms:x86_64-pc-windows-msvc",
        "--@harfbuzz//:freetype=@freetype",
    )
    for label, rc_path in (
        ("host bazelrc", project_root / "bazel" / "engrave_mcp.bazelrc"),
        ("engine bazelrc", source_root / "bazel" / "engrave.bazelrc"),
    ):
        if rc_path.is_file():
            rc_text = rc_path.read_text(encoding="utf-8")
            for flag in expected_rc_flags:
                if flag not in rc_text:
                    errors.append(f"missing {flag} in {label}: {rc_path}")

    host_ver = project_root / ".bazelversion"
    eng_ver = source_root / ".bazelversion"
    if host_ver.is_file() and eng_ver.is_file():
        hv = host_ver.read_text(encoding="utf-8").strip()
        ev = eng_ver.read_text(encoding="utf-8").strip()
        if hv != ev:
            errors.append(f".bazelversion mismatch: host {hv!r} != engine {ev!r}")

    host_build = project_root / "BUILD.bazel"
    if host_build.is_file():
        build_text = host_build.read_text(encoding="utf-8")
        if "@engrave//bazel:asan_msvc" not in build_text or "-asan-stack-dynamic-alloca=0" not in build_text:
            errors.append(
                "host BUILD.bazel must pass -asan-stack-dynamic-alloca=0 under @engrave//bazel:asan_msvc "
                "(Win64 ASan WinEH catch$ unwind safety)"
            )

    manifest_path = project_root / "engrave_mcp" / "utf8.manifest"
    if manifest_path.is_file():
        manifest_text = manifest_path.read_text(encoding="utf-8")
        for needle in (">UTF-8</activeCodePage>", ">SegmentHeap</heapType>", 'level="asInvoker"'):
            if needle not in manifest_text:
                errors.append(f"engrave_mcp/utf8.manifest missing required setting {needle!r}")

    try:
        read_host_version(project_root)
    except (OSError, ValueError) as error:
        errors.append(str(error))
    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--check",
        action="store_true",
        help="validate checked-in Bazel build inputs (default)",
    )
    parser.add_argument(
        "--engine-source",
        "--source-root",
        dest="source_root",
        type=Path,
        help="engine checkout to read (default: vendor/engrave)",
    )
    args = parser.parse_args(argv)

    project_root = Path(__file__).resolve().parents[1]
    source_root = (args.source_root or (project_root / "vendor" / "engrave")).resolve()

    errors = validate(project_root, source_root)
    if errors:
        for error in errors:
            print(f"error: {error}", file=sys.stderr)
        return 1
    print("Bazel build inputs verified")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
