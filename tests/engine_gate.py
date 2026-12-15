#!/usr/bin/env python3
"""Host entry point for the fork-owned engine gate.

By default the gate runs on the host's profile build: engine_tests is built with
scripts/bbuild.py into build/<profile>, which ordinary host work keeps warm, and
the gate gets --skip-build --build-dir. With --goldens-only it builds
just the capture and semantic probes. Passing --build-dir, or an --engine-source
other than the submodule, selects the standalone fork build while sharing this
checkout's Bazel repository and action caches unless overridden.

Unless --pixi-manifest is given, the gate uses this project's Pixi environment
(pixi.lock) for test tools and font fixtures.
"""

import argparse
import os
import subprocess
import sys
import time
from pathlib import Path


def resolve_dispatch_prefix(args: list[str], project: Path, *, now: str | None = None) -> tuple[Path, list[str], bool]:
    submodule = (project / "vendor/engrave").resolve()
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--engine-source", type=Path, default=submodule)
    parser.add_argument("--pixi-manifest", type=Path)
    parser.add_argument("--repo-cache", type=Path)
    parser.add_argument("--disk-cache", type=Path)
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--assets", type=Path)
    parser.add_argument("--soundfont", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--no-audio", action="store_true")
    parser.add_argument("--unit", action="store_true")
    parser.add_argument("--profile", default="release")
    parser.add_argument("--skip-build", action="store_true")
    parser.add_argument("--goldens-only", action="store_true")
    parsed, _ = parser.parse_known_args(args)
    root = parsed.engine_source.resolve()
    help_requested = any(arg in ("-h", "--help") for arg in args)
    prefix: list[str] = []
    if parsed.pixi_manifest is None:
        prefix += ["--pixi-manifest", str(project / "pixi.toml")]
    if root == submodule and not help_requested:
        if parsed.assets is None:
            prefix += ["--assets", str(project / ".runtime/assets")]
        if parsed.soundfont is None and not parsed.no_audio and not parsed.unit:
            default_soundfont = project / ".runtime/soundfonts/FluidR3Mono_GM.sf3"
            if default_soundfont.is_file():
                prefix += ["--soundfont", str(default_soundfont)]
        if parsed.output is None:
            stamp = now if now is not None else time.strftime("%Y%m%d-%H%M%S")
            prefix += ["--output", str(project / "notes/runs" / f"engine-gate-{stamp}")]
    needs_host_build = False
    if parsed.build_dir is None and root == submodule:
        needs_host_build = not parsed.skip_build and not help_requested
        if not needs_host_build and not help_requested:
            prefix += ["--build-dir", str(project / "build" / parsed.profile)]
    else:
        if parsed.repo_cache is None:
            repo_cache = os.environ.get("ENGRAVE_BAZEL_REPO_CACHE", "").strip()
            prefix += [
                "--repo-cache",
                str(Path(repo_cache).expanduser().resolve())
                if repo_cache
                else str(project / "build/.bazel_repo_cache"),
            ]
        if parsed.disk_cache is None:
            disk_cache = os.environ.get("ENGRAVE_BAZEL_DISK_CACHE", "").strip()
            prefix += [
                "--disk-cache",
                str(Path(disk_cache).expanduser().resolve())
                if disk_cache
                else str(project / "build/.bazel_disk_cache"),
            ]
    return root, prefix, needs_host_build


def main(args: list[str], project: Path) -> int:
    root, prefix, needs_host_build = resolve_dispatch_prefix(args, project)
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--profile", default="release")
    parser.add_argument("--goldens-only", action="store_true")
    parser.add_argument("--unit", action="store_true")
    parser.add_argument("--refresh-deps", "--sync-deps", dest="refresh_deps", action="store_true")
    parsed, _ = parser.parse_known_args(args)
    help_requested = any(arg in ("-h", "--help") for arg in args)
    is_submodule = root == (project / "vendor/engrave").resolve()
    if parsed.refresh_deps and not is_submodule:
        print(
            "engine_gate: --refresh-deps/--sync-deps is only supported for the pinned vendor/engrave submodule",
            file=sys.stderr,
        )
        return 2
    # When testing the pinned submodule, check (or refresh) both host and engine module deps
    # once via the single warm host Bazel server and pass --skip-module-deps to gate.py.
    if is_submodule:
        deps_flags = ["--refresh-deps"] if parsed.refresh_deps else ["--check"]
        if not help_requested and not parsed.goldens_only:
            prefix += ["--skip-module-deps"]
    else:
        deps_flags = ["--check", "--host-only"]
    if not needs_host_build and not help_requested:
        checked = subprocess.call(
            [
                sys.executable,
                str(project / "scripts/bbuild.py"),
                "--profile",
                parsed.profile,
                "module-deps",
                *deps_flags,
            ],
            cwd=project,
        )
        if checked:
            return checked
    if needs_host_build:
        if parsed.goldens_only:
            build_targets = ["engrave_output_probe", "semantic_dump"]
        elif parsed.unit:
            build_targets = ["engrave_core_tests"]
        else:
            build_targets = ["engine_tests"]
        built = subprocess.call(
            [
                sys.executable,
                str(project / "scripts/bbuild.py"),
                "--profile",
                parsed.profile,
                *deps_flags,
                "build",
                *build_targets,
            ],
            cwd=project,
        )
        if built:
            return built
        prefix += ["--skip-build", "--build-dir", str(project / "build" / parsed.profile)]
    forward_args = [arg for arg in args if arg not in ("--refresh-deps", "--sync-deps")]
    args = [*prefix, *forward_args]
    env = os.environ.copy()
    env["PYTHONPATH"] = os.pathsep.join((str(root / "tests"), str(root / "tools"), os.environ.get("PYTHONPATH", "")))
    return subprocess.call([sys.executable, str(root / "tests/gate.py"), *args], env=env)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:], Path(__file__).resolve().parents[1]))
