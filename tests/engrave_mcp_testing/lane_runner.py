#!/usr/bin/env python3
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from collections.abc import Callable
from concurrent.futures import FIRST_COMPLETED, ThreadPoolExecutor, wait
from dataclasses import dataclass
from pathlib import Path

from engrave_testing.links import setup_link

from engrave_mcp_testing.paths import REPO_ROOT

BUILD_PROFILES = ("release", "dist", "debug", "releasedbg", "asan", "tsan")
DEFAULT_ENGINE_SOURCE = REPO_ROOT / "vendor/engrave"
DEFAULT_ASSETS = REPO_ROOT / ".runtime/assets"
DEFAULT_SOUNDFONT = REPO_ROOT / "vendor/engrave/tests/data/engine_audio/sine.sf2"
DEFAULT_OUTPUT = REPO_ROOT / "notes/runs/host-lanes"


def execute_schedule(
    lanes: list[str], jobs: int, execute: Callable[[str], tuple[int, float]]
) -> dict[str, tuple[int, float]]:
    results: dict[str, tuple[int, float]] = {}
    for exclusive, workers in ((False, jobs), (True, 1)):
        pending = [lane for lane in lanes if (lane in EXCLUSIVE_LANES) == exclusive]
        with ThreadPoolExecutor(max_workers=workers) as pool:
            running: dict[object, str] = {}
            while pending or running:
                for lane in pending[:]:
                    if len(running) >= workers:
                        break
                    running[pool.submit(execute, lane)] = lane
                    pending.remove(lane)
                done, _ = wait(running, return_when=FIRST_COMPLETED)
                for future in done:
                    results[running.pop(future)] = future.result()
    return results


def run_output_directory(output: Path | None, tag: str | None) -> Path:
    root = (output or DEFAULT_OUTPUT).resolve()
    root.mkdir(parents=True, exist_ok=True)
    if output is not None and tag is None:
        return root
    return Path(tempfile.mkdtemp(prefix=f"run-{tag}-" if tag else "run-", dir=root))


def discover_build_dir(repo_root: Path, profile: str = "release") -> Path:
    return repo_root / "build" / profile


def build_profile(repo_root: Path, build_dir: Path, fallback: str) -> str:
    return next(
        (profile for profile in BUILD_PROFILES if build_dir == discover_build_dir(repo_root, profile).resolve()),
        fallback,
    )


def required_binaries(lanes: list[str]) -> set[str]:
    return {binary for lane in lanes for binary in LANES_BY_NAME[lane].binaries}


def build_required_binaries(repo_root: Path, build_dir: Path, profile: str, binaries: set[str]) -> None:
    if not binaries:
        return
    profile = build_profile(repo_root, build_dir, profile)
    build_options = (
        [] if build_dir == discover_build_dir(repo_root, profile).resolve() else ["--build-directory", str(build_dir)]
    )
    target_names = {"engrave-mcp": "engrave_mcp", "engrave-mcp-test": "engrave_mcp_test"}
    targets = sorted(target_names.get(binary, binary) for binary in binaries)
    print(f"Building {', '.join(targets)} in {build_dir} ({profile})", flush=True)
    result = subprocess.run(
        [
            sys.executable,
            str(repo_root / "scripts/bbuild.py"),
            "--profile",
            profile,
            *build_options,
            "build",
            *targets,
        ],
        cwd=repo_root,
    )
    if result.returncode:
        raise SystemExit(f"Error: target build failed with exit code {result.returncode}")


def check_preflight_binaries(build_dir: Path, exe_suffix: str, binaries: set[str]) -> None:
    if not build_dir.is_dir():
        sys.stderr.write(f"Error: build dir does not exist or is not a directory: {build_dir}\n")
        sys.exit(2)
    missing = [
        f"{binary_name}{exe_suffix}"
        for binary_name in sorted(binaries)
        if not (build_dir / f"{binary_name}{exe_suffix}").is_file()
    ]
    if missing:
        sys.stderr.write(
            f"Error: build dir {build_dir} lacks expected binaries ({len(missing)} missing):\n"
            + "\n".join(f"  - {m}" for m in missing)
            + "\n"
        )
        sys.exit(2)


def check_preflight_eol(repo_root: Path) -> None:
    try:
        res = subprocess.run(
            ["git", "ls-files", "--eol"],
            cwd=repo_root,
            capture_output=True,
            text=True,
            check=True,
        )
    except Exception as e:
        sys.stderr.write(f"Error running git ls-files --eol: {e}\n")
        sys.exit(2)

    violations = []
    boms = []
    for line in res.stdout.splitlines():
        if not line or "\t" not in line:
            continue
        meta, path = line.split("\t", 1)
        tokens = meta.split()
        if len(tokens) < 2:
            continue
        i_eol, w_eol, attrs = tokens[0], tokens[1], tokens[2:]
        binary = any("-text" in a for a in attrs)
        crlf_allowed = binary or any("eol=crlf" in a for a in attrs)
        if (w_eol == "w/mixed" and not binary) or (w_eol == "w/crlf" and not crlf_allowed):
            violations.append((path, w_eol, " ".join(attrs)))
        if not binary and i_eol != "i/-text":
            try:
                with open(repo_root / path, "rb") as f:
                    if f.read(3) == b"\xef\xbb\xbf":
                        boms.append(path)
            except OSError:
                pass

    if violations:
        sys.stderr.write(
            f"Error: git ls-files --eol in {repo_root} shows unexpected CRLF/mixed line endings in {len(violations)} file(s):\n"
            + "\n".join(f"  - {p}: {w} ({a})" for p, w, a in violations[:25])
            + "\n"
        )
        sys.exit(2)
    if boms:
        sys.stderr.write(
            f"Error: {len(boms)} text file(s) in {repo_root} start with a UTF-8 BOM:\n"
            + "\n".join(f"  - {p}" for p in boms[:25])
            + "\n"
        )
        sys.exit(2)


@dataclass(frozen=True)
class LaneContext:
    repo_root: Path
    build_dir: Path
    engine_source: Path
    assets: Path
    soundfont: Path
    output: Path
    testcwd: Path
    exe_suffix: str
    profile: str = "release"


@dataclass(frozen=True)
class Command:
    argv: list[str]
    cwd: Path
    env: dict[str, str]


@dataclass(frozen=True)
class ParallelCommands:
    commands: list[Command]


type Step = Command | ParallelCommands
type Argument = str | Callable[[LaneContext], str | list[str]]
type Builder = Callable[[LaneContext], list[Step]]


@dataclass(frozen=True)
class Lane:
    name: str
    build: Builder
    binaries: tuple[str, ...] = ("engrave-mcp",)
    default: bool = True
    exclusive: bool = False


def _path(attribute: str, *parts: str) -> Argument:
    return lambda context: str(getattr(context, attribute).joinpath(*parts))


def _binary(name: str) -> Argument:
    return lambda context: str(context.build_dir / f"{name}{context.exe_suffix}")


def _arguments(context: LaneContext, arguments: tuple[Argument, ...]) -> list[str]:
    result = []
    for argument in arguments:
        value = argument(context) if callable(argument) else argument
        result.extend(value if isinstance(value, list) else [value])
    return result


def _command(
    *arguments: Argument,
    cwd: str = "testcwd",
    env: dict[str, Argument] | None = None,
) -> Builder:
    def build(context: LaneContext) -> list[Step]:
        extra_env = {key: _arguments(context, (value,))[0] for key, value in (env or {}).items()}
        return [Command(_arguments(context, arguments), getattr(context, cwd), extra_env)]

    return build


def _script(name: str, *arguments: Argument, **options) -> Builder:
    return _command(sys.executable, _path("repo_root", "tests/integration", f"test_{name}.py"), *arguments, **options)


def _host(
    name: str,
    output: str,
    *,
    binary: str = "engrave-mcp",
    soundfont: bool = False,
    upstream: bool = False,
    before_soundfont: tuple[Argument, ...] = (),
    extra: tuple[Argument, ...] = (),
) -> Builder:
    arguments: list[Argument] = ["--binary", _binary(binary), "--resources", _path("assets"), *before_soundfont]
    if soundfont:
        arguments += ["--soundfont", _path("soundfont")]
    if upstream:
        arguments += ["--upstream", _path("engine_source")]
    arguments += [*extra, "--output", _path("output", output)]
    return _script(name, *arguments)


def _sequence(*builders: Builder) -> Builder:
    return lambda context: [step for build in builders for step in build(context)]


def _parallel(*builders: Builder) -> Builder:
    def build(context: LaneContext) -> list[Step]:
        commands: list[Command] = []
        for builder in builders:
            for step in builder(context):
                if isinstance(step, ParallelCommands):
                    commands.extend(step.commands)
                else:
                    commands.append(step)
        return [ParallelCommands(commands)]

    return build


LANES = (
    Lane("staging_test", _command(_binary("staging_test")), binaries=("staging_test",)),
    Lane("native_includes", _script("native_includes"), binaries=()),
    Lane(
        "windows_manifest",
        _script("windows_manifest", "--build-dir", _path("build_dir")),
        binaries=("engrave-mcp", "engrave-mcp-test", "engrave_output_test") if sys.platform == "win32" else (),
    ),
    Lane(
        "host_api",
        _host(
            "host_api",
            "host-api",
            binary="host_api_test",
            soundfont=True,
            extra=("--replacement-soundfont", _path("repo_root", "vendor/engrave/tests/data/engine_audio/sine.sf2")),
        ),
        binaries=("host_api_test",),
    ),
    Lane(
        "tool_schema",
        _script("tool_schema", "--dump", _binary("registry_dump"), "--registry-test", _binary("registry_test")),
        binaries=("registry_dump", "registry_test"),
    ),
    Lane(
        "transport",
        _script(
            "transport",
            _binary("engrave-mcp"),
            _path("output", "transport.json"),
            env={"ENGRAVE_MCP_TEST_BINARY": _binary("engrave-mcp-test")},
        ),
        binaries=("engrave-mcp", "engrave-mcp-test"),
    ),
    Lane("cli", _host("cli", "cli")),
    Lane("mcp_smoke", _script("mcp_smoke", env={"ENGRAVE_MCP_OUTPUT": _path("output", "smoke")})),
    Lane("version_info", _host("version_info", "version-info", upstream=True)),
    Lane(
        "package_strip",
        _script("package_strip", "--binary", _binary("engrave-mcp"), "--output", _path("output", "package-strip")),
    ),
    Lane(
        "audio_budget",
        _parallel(
            _host("audio_output_budget", "test_audio_output_budget", binary="engrave-mcp-test", soundfont=True),
            _host("audio_repeat_budget", "test_audio_repeat_budget", binary="engrave-mcp-test", soundfont=True),
        ),
        binaries=("engrave-mcp-test",),
    ),
    Lane(
        "audio_lane",
        _host("audio_lane", "audio-lane", binary="engrave-mcp-test", soundfont=True),
        binaries=("engrave-mcp-test",),
    ),
    Lane(
        "async_session",
        _host("async_session", "async", binary="engrave-mcp-test", soundfont=True, before_soundfont=("--test-hooks",)),
        binaries=("engrave-mcp-test",),
    ),
    Lane(
        "live_export",
        _host("live_export", "live_export", binary="engrave-mcp-test", soundfont=True, extra=("--phase", "main")),
        binaries=("engrave-mcp-test",),
    ),
    Lane(
        "live_audio_parity",
        _host(
            "live_audio",
            "live_audio_parity",
            soundfont=True,
            extra=("--phase", "parity"),
        ),
        binaries=("engrave-mcp",),
    ),
    # Publication cancellation watchdog window requires isolation from other lanes.
    Lane(
        "live_publication_cancel",
        _host("live_publication_cancel", "live_publication_cancel", binary="engrave-mcp-test"),
        binaries=("engrave-mcp-test",),
        exclusive=True,
    ),
    # Tight cancellation (p95 <= 50 ms, max <= 100 ms) and watchdog deadlines require isolation.
    Lane(
        "live_audio",
        _host(
            "live_audio",
            "live_audio",
            soundfont=True,
            extra=("--test-binary", _binary("engrave-mcp-test"), "--phase", "timing"),
        ),
        binaries=("engrave-mcp", "engrave-mcp-test"),
        exclusive=True,
    ),
    Lane(
        "document_stress",
        _script("document_stress", env={"ENGRAVE_MCP_STRESS_OUTPUT": _path("output", "document_stress")}),
        default=False,
        exclusive=True,
    ),
    Lane(
        "live_queued_cancel",
        _host("live_queued_cancel", "live_queued_cancel", binary="engrave-mcp-test", soundfont=True),
        binaries=("engrave-mcp-test",),
        default=False,
        exclusive=True,
    ),
    Lane(
        "transport_wakeup",
        _host("transport_wakeup", "transport_wakeup.json"),
        default=False,
        exclusive=True,
    ),
    Lane(
        "bazel_incremental",
        _script(
            "bazel_incremental",
            "--profile",
            lambda context: context.profile,
            "--binary",
            _binary("engrave-mcp"),
            "--output",
            _path("output", "bazel_incremental"),
            "--assets",
            _path("assets"),
            cwd="repo_root",
        ),
        binaries=("engrave-mcp", "registry_dump"),
        default=False,
        exclusive=True,
    ),
)

if sys.platform.startswith("linux"):
    LANES += (
        Lane(
            "publication_test",
            _command(_binary("publication_test"), _path("output", "publication")),
            binaries=("publication_test",),
        ),
    )

LANES_BY_NAME = {lane.name: lane for lane in LANES}
LANE_NAMES = list(LANES_BY_NAME)
DEFAULT_LANES = [lane.name for lane in LANES if lane.default]
# Audio parity and latency use the longer corpus/timing runs locally. The CI group
# keeps sine-fixture audio, budget, async and publication coverage on both OSes.
LANE_GROUPS = {
    "milestone": DEFAULT_LANES,
    "ci": [lane for lane in DEFAULT_LANES if lane not in {"live_audio", "live_audio_parity"}],
}
EXCLUSIVE_LANES = {lane.name for lane in LANES if lane.exclusive}


def _run_parallel(commands: list[Command], base_env: dict[str, str], log_file) -> int:
    if not commands:
        return 0

    def run_one(command: Command) -> subprocess.CompletedProcess[bytes]:
        env = dict(base_env, **command.env) if command.env else base_env
        return subprocess.run(
            command.argv,
            cwd=command.cwd,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )

    with ThreadPoolExecutor(max_workers=len(commands)) as pool:
        completed = list(pool.map(run_one, commands))
    code = 0
    for result in completed:
        if result.stdout:
            log_file.write(result.stdout)
        if result.returncode and code == 0:
            code = result.returncode
    log_file.flush()
    return code


def run_lane(
    lane: str,
    repo_root: Path,
    build_dir: Path,
    engine_source: Path,
    assets: Path,
    soundfont: Path,
    output: Path,
    testcwd: Path,
    base_env: dict[str, str],
    exe_suffix: str,
    log_file,
    profile: str = "release",
) -> int:
    spec = LANES_BY_NAME.get(lane)
    if spec is None:
        sys.stderr.write(f"Unknown lane: {lane}\n")
        return 1
    context = LaneContext(repo_root, build_dir, engine_source, assets, soundfont, output, testcwd, exe_suffix, profile)
    code = 0
    for step in spec.build(context):
        if isinstance(step, ParallelCommands):
            code = _run_parallel(step.commands, base_env, log_file)
        else:
            env = dict(base_env, **step.env) if step.env else base_env
            code = subprocess.run(
                step.argv, cwd=step.cwd, env=env, stdout=log_file, stderr=subprocess.STDOUT
            ).returncode
        if code:
            break
    return code


def main() -> None:
    parser = argparse.ArgumentParser(description="Run engrave-mcp acceptance test lanes.", allow_abbrev=False)
    parser.add_argument(
        "--build-dir",
        type=Path,
        default=None,
        help="Directory containing compiled binaries (default: build/<profile>)",
    )
    parser.add_argument(
        "--profile",
        choices=BUILD_PROFILES,
        default="release",
        help="Profile for the default or a custom build directory (default: release)",
    )
    parser.add_argument(
        "--no-build", action="store_true", help="Skip the preflight build; some lanes build as part of their checks"
    )
    parser.add_argument(
        "--engine-source",
        type=Path,
        default=DEFAULT_ENGINE_SOURCE,
        help="Path to engine source repository (default: vendor/engrave)",
    )
    parser.add_argument(
        "--assets",
        type=Path,
        default=DEFAULT_ASSETS,
        help="Path to assets-50 resources directory (default: .runtime/assets)",
    )
    parser.add_argument(
        "--soundfont",
        type=Path,
        default=DEFAULT_SOUNDFONT,
        help="Path to SoundFont file (default: vendor/engrave/tests/data/engine_audio/sine.sf2)",
    )
    parser.add_argument(
        "--output",
        type=Path,
        help="Evidence directory (default: a new run under notes/runs/host-lanes; --tag creates a child directory)",
    )
    parser.add_argument("-j", "--jobs", type=int, default=min(12, max(2, os.cpu_count() or 4)))
    parser.add_argument("--list-lanes", action="store_true", help="Print the selected schedule without running lanes")
    parser.add_argument("--list-binaries", action="store_true", help="Print required build targets for the selection")
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--group", choices=LANE_GROUPS, default="milestone")
    selection.add_argument("--only", type=str, default=None, help="Comma-separated list of lanes to run")
    parser.add_argument("--tag", type=str, default=None, help="Optional run tag")
    args = parser.parse_args()

    repo_root = REPO_ROOT
    if args.jobs < 1:
        parser.error("--jobs must be at least 1")

    exe_suffix = ".exe" if sys.platform == "win32" else ""

    selected_lanes = LANE_GROUPS[args.group]
    if args.only is not None:
        requested = [item.strip() for item in args.only.split(",") if item.strip()]
        if not requested:
            sys.stderr.write("Error: --only selects no lanes\n")
            sys.exit(1)
        for name in requested:
            if name not in LANE_NAMES:
                sys.stderr.write(f"Error: Unknown lane: {name}\n")
                sys.exit(1)
        selected_lanes = [lane for lane in LANE_NAMES if lane in requested]

    if args.list_binaries:
        print("\n".join(sorted(required_binaries(selected_lanes))))
        return

    if args.list_lanes:
        for exclusive in (False, True):
            for lane in selected_lanes:
                if (lane in EXCLUSIVE_LANES) != exclusive:
                    continue
                phase = "exclusive" if exclusive else "parallel"
                print(f"{phase}: {lane}")
        return

    build_dir = (args.build_dir or discover_build_dir(repo_root, args.profile)).resolve()
    engine_source = args.engine_source.resolve()
    assets = args.assets.resolve()
    soundfont = args.soundfont.resolve()
    if args.tag is not None and not re.fullmatch(r"[a-zA-Z0-9_-][a-zA-Z0-9_.-]{0,63}", args.tag):
        parser.error("--tag must be a simple run label (letters, digits, '_', '-' or '.')")

    manifest = repo_root / "sha256.json"
    if manifest.is_file():
        for name, expected in json.loads(manifest.read_text(encoding="utf-8")).items():
            path = (repo_root / name).resolve()
            if not path.is_relative_to(repo_root) or not path.is_file():
                raise SystemExit(f"Invalid archive member: {name}")
            if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
                raise SystemExit(f"Archive hash mismatch: {name}")
    else:
        check_preflight_eol(repo_root)
        include_check = subprocess.run(
            [
                sys.executable,
                str(repo_root / "scripts/check_native_includes.py"),
                "--engine-source",
                str(engine_source),
            ],
            cwd=repo_root,
        )
        if include_check.returncode:
            raise SystemExit("Error: native include boundary check failed")
        rules_check = subprocess.run(
            [sys.executable, str(repo_root / "scripts/check_repo_rules.py")],
            cwd=repo_root,
        )
        if rules_check.returncode:
            raise SystemExit("Error: repo rules check failed")
    check_preflight_eol(engine_source)

    binaries = required_binaries(selected_lanes)
    if not args.no_build:
        build_required_binaries(repo_root, build_dir, args.profile, binaries)
    check_preflight_binaries(build_dir, exe_suffix, binaries)

    output = run_output_directory(args.output, args.tag)
    base_env = os.environ.copy()
    base_env["ENGRAVE_MCP_BINARY"] = str(build_dir / f"engrave-mcp{exe_suffix}")
    base_env["ENGRAVE_MCP_SOUNDFONT"] = str(soundfont)
    base_env["ENGRAVE_MCP_RESOURCES"] = str(assets)
    base_env["MUSESCORE_ENGINE_SOURCE"] = str(engine_source)
    base_env["ENGRAVING_TESTS_DATA_ROOT"] = str(engine_source / "engrave/tests/score")
    base_env["PYTHONDONTWRITEBYTECODE"] = "1"

    summary_lines = []
    if args.only is None:
        notice = (
            f"lanes outside {args.group} group: {', '.join(lane for lane in LANE_NAMES if lane not in selected_lanes)}"
        )
        print(notice, flush=True)
        summary_lines.append(notice)

    def execute(lane: str) -> tuple[int, float]:
        log_path = output / f"{lane}.log"
        t0 = time.perf_counter()
        with open(log_path, "wb") as log_file:
            try:
                testcwd = output / lane / "cwd"
                (testcwd / "vendor").mkdir(parents=True, exist_ok=True)
                (testcwd / "tests").mkdir(exist_ok=True)
                setup_link(repo_root / "vendor/engrave/tests/data/inputs", testcwd / "fixtures")
                setup_link(engine_source, testcwd / "vendor/engrave")
                tmp = output / lane / "tmp"
                tmp.mkdir(parents=True, exist_ok=True)
                lane_env = dict(base_env, TEMP=str(tmp), TMP=str(tmp), TMPDIR=str(tmp))
                code = run_lane(
                    lane=lane,
                    repo_root=repo_root,
                    build_dir=build_dir,
                    engine_source=engine_source,
                    assets=assets,
                    soundfont=soundfont,
                    output=output,
                    testcwd=testcwd,
                    base_env=lane_env,
                    exe_suffix=exe_suffix,
                    log_file=log_file,
                    profile=build_profile(repo_root, build_dir, args.profile),
                )
            except Exception as e:
                log_file.write(f"Lane execution failed with exception: {e}\n".encode())
                code = 1
        return code, time.perf_counter() - t0

    results = execute_schedule(selected_lanes, args.jobs, execute)
    failed_count = 0
    for lane in selected_lanes:
        code, elapsed = results[lane]
        log_path = output / f"{lane}.log"
        status = "PASSED" if code == 0 else "FAILED"
        if code != 0:
            failed_count += 1
        line = f"{lane:<24} {status:<7} exit={code:<4} {elapsed:>5.1f}s  {log_path}"
        print(line, flush=True)
        summary_lines.append(line)

    overall_status = "FAILED" if failed_count > 0 else "PASSED"
    overall_line = f"overall: {overall_status} ({len(selected_lanes)} lanes; {failed_count} failed)"
    print(overall_line, flush=True)
    summary_lines.append(overall_line)
    (output / "summary.txt").write_text("\n".join(summary_lines) + "\n", encoding="utf-8")
    sys.exit(1 if failed_count > 0 else 0)


if __name__ == "__main__":
    main()
