#!/usr/bin/env python3
"""Unified milestone verification driver across release, ASan/UBSan, and TSan profiles.

For `release`, performs a single `all_binaries` build (unless `--skip-build`)
and runs `tests/engine_gate.py --skip-build` followed by `tests/run_lanes.py --no-build`.
For Linux `asan` and `tsan`, performs a single build of all required host and
engine test binaries (unless `--skip-build`) and executes every test and shard
in one unified parallel worker pool with isolated per-task working/temp
directories, followed by sanitizer report verification.
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import threading
import time
from collections.abc import Sequence
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass, field
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]

VALID_PROFILES = ("release", "asan", "tsan")

RELEASE_BUILD_TARGETS = ("all_binaries",)

ASAN_BUILD_TARGETS = (
    "engrave_mcp",
    "engrave_mcp_test",
    "host_api_test",
    "staging_test",
    "publication_test",
    "registry_test",
    "engrave_core_tests",
    "engrave_output_test",
    "engrave_output_probe",
    "engraving_playback_tests",
    "mpe_tests",
)

TSAN_BUILD_TARGETS = (
    "engrave_mcp",
    "engrave_mcp_test",
    "host_api_test",
    "engrave_output_test",
    "engrave_output_probe",
)

PROFILE_TARGETS = {"release": RELEASE_BUILD_TARGETS, "asan": ASAN_BUILD_TARGETS, "tsan": TSAN_BUILD_TARGETS}

CORE_SHARDS = 4
OUTPUT_SHARDS = 8
HOST_API_SHARDS = 4
TSAN_OUTPUT_FILTERS = ("AudioInternal/*", "Output/ParallelPng*", "RuntimeAssets/*")

DEFAULT_ASAN_OPTIONS = "detect_leaks=1:halt_on_error=1"
DEFAULT_UBSAN_OPTIONS = "halt_on_error=1:print_stacktrace=1"
DEFAULT_TSAN_OPTIONS = "halt_on_error=1:second_deadlock_stack=1"

FAILURE_TAIL_BYTES = 16384


@dataclass(frozen=True)
class TaskSpec:
    name: str
    argv: list[str]
    cwd: Path | None = None
    env: dict[str, str] = field(default_factory=dict)
    use_isolated_tmp: bool = True


@dataclass(frozen=True)
class TaskResult:
    name: str
    returncode: int
    seconds: float
    log_path: Path | None = None


@dataclass(frozen=True)
class PhaseSummary:
    profile: str
    passed: bool
    seconds: float
    tasks: list[TaskResult]
    sanitizer_reports: list[Path] = field(default_factory=list)


def default_profiles(platform: str | None = None) -> list[str]:
    plat = sys.platform if platform is None else platform
    return ["release"] if plat == "win32" else ["release", "asan", "tsan"]


def parse_profiles(raw: str | None, platform: str | None = None) -> list[str]:
    if raw is None:
        return default_profiles(platform)
    items = [item.strip() for item in raw.split(",") if item.strip()]
    if not items:
        raise ValueError("--profiles must select at least one profile")
    selected: list[str] = []
    for item in items:
        if item not in VALID_PROFILES:
            raise ValueError(f"unknown profile {item!r}; valid profiles: {', '.join(VALID_PROFILES)}")
        if item not in selected:
            selected.append(item)
    return selected


def default_jobs(cpu_count: int | None = None) -> int:
    cpus = os.cpu_count() if cpu_count is None else cpu_count
    return min(12, max(4, cpus or 4))


def with_log_path(existing: str | None, fallback: str, log_path: Path) -> str:
    raw = existing.strip() if existing and existing.strip() else fallback
    tokens = [tok for tok in raw.split(":") if tok and not tok.startswith("log_path=")]
    tokens.append(f"log_path={log_path}")
    return ":".join(tokens)


def build_command(
    repo_root: Path,
    profile: str,
    targets: Sequence[str],
    *,
    build_dir: Path | None = None,
    build_jobs: int | None = None,
    python_exe: str | None = None,
) -> list[str]:
    cmd = [python_exe or sys.executable, str(repo_root / "scripts/bbuild.py"), "--profile", profile]
    if build_dir is not None:
        default_dir = (repo_root / "build" / profile).resolve()
        if build_dir.resolve() != default_dir:
            cmd += ["--build-directory", str(build_dir)]
    if build_jobs is not None:
        cmd += ["-j", str(build_jobs)]
    cmd += ["build", *targets]
    return cmd


def release_tasks(
    repo_root: Path,
    output_root: Path,
    *,
    build_dir: Path | None = None,
    jobs: int | None = None,
    quick: bool = False,
    assets: Path | None = None,
    soundfont: Path | None = None,
    python_exe: str | None = None,
) -> list[TaskSpec]:
    py = python_exe or sys.executable
    gate_cmd = [
        py,
        str(repo_root / "tests/engine_gate.py"),
        "--skip-build",
        "--profile",
        "release",
        "--output",
        str(output_root / "release-gate"),
    ]
    if build_dir is not None:
        gate_cmd += ["--build-dir", str(build_dir)]
    if assets is not None:
        gate_cmd += ["--assets", str(assets)]
    if soundfont is not None:
        gate_cmd += ["--soundfont", str(soundfont)]
    if jobs is not None:
        gate_cmd += ["-J", str(jobs)]
    if quick:
        gate_cmd.append("--quick")

    lanes_cmd = [
        py,
        str(repo_root / "tests/run_lanes.py"),
        "--group",
        "milestone",
        "--no-build",
        "--profile",
        "release",
        "--output",
        str(output_root / "release-lanes"),
    ]
    if build_dir is not None:
        lanes_cmd += ["--build-dir", str(build_dir)]
    if assets is not None:
        lanes_cmd += ["--assets", str(assets)]
    if soundfont is not None:
        lanes_cmd += ["--soundfont", str(soundfont)]
    if jobs is not None:
        lanes_cmd += ["-j", str(jobs)]

    return [
        TaskSpec(name="release-gate", argv=gate_cmd, cwd=repo_root, use_isolated_tmp=False),
        TaskSpec(name="release-lanes", argv=lanes_cmd, cwd=repo_root, use_isolated_tmp=False),
    ]


def asan_tasks(
    repo_root: Path,
    build_dir: Path,
    profile_out: Path,
    *,
    assets: Path,
    sine: Path,
    sine_alt: Path,
    fonts: Path,
    python_exe: str | None = None,
) -> list[TaskSpec]:
    py = python_exe or sys.executable
    data = repo_root / "vendor/engrave/tests/data/inputs"
    engraving_data = repo_root / "vendor/engrave/src/engraving/tests"
    mnx_out = profile_out / "mnx-export"
    tasks: list[TaskSpec] = []

    # Schedule heaviest suites and shards first so long tails start immediately.
    for shard in range(OUTPUT_SHARDS):
        tasks.append(
            TaskSpec(
                name=f"engrave_output_test-shard{shard}",
                argv=[
                    str(build_dir / "engrave_output_test"),
                    f"--assets={assets}",
                    f"--corpus={data / 'golden'}",
                    f"--corpus={data / 'audio'}",
                    f"--soundfont={sine}",
                    f"--soundfont={sine_alt}",
                    f"--native-fonts={fonts}",
                ],
                env={"TEST_TOTAL_SHARDS": str(OUTPUT_SHARDS), "TEST_SHARD_INDEX": str(shard)},
            )
        )

    for shard in range(CORE_SHARDS):
        tasks.append(
            TaskSpec(
                name=f"engrave_core_tests-shard{shard}",
                argv=[
                    str(build_dir / "engrave_core_tests"),
                    f"--assets={assets}",
                    f"--golden-corpus={data / 'golden'}",
                    f"--inputs-corpus={data}",
                    f"--mnx-out={mnx_out}",
                ],
                env={"TEST_TOTAL_SHARDS": str(CORE_SHARDS), "TEST_SHARD_INDEX": str(shard)},
            )
        )

    tasks.extend(
        [
            TaskSpec(
                name="host_api",
                argv=[
                    py,
                    str(repo_root / "tests/integration/test_host_api.py"),
                    "--binary",
                    str(build_dir / "host_api_test"),
                    "--resources",
                    str(assets),
                    "--soundfont",
                    str(sine),
                    "--replacement-soundfont",
                    str(sine),
                    "--output",
                    str(profile_out / "host-api"),
                    "--shards",
                    str(HOST_API_SHARDS),
                ],
            ),
            TaskSpec(
                name="audio_lane",
                argv=[
                    py,
                    str(repo_root / "tests/integration/test_audio_lane.py"),
                    "--binary",
                    str(build_dir / "engrave-mcp-test"),
                    "--resources",
                    str(assets),
                    "--soundfont",
                    str(sine),
                    "--output",
                    str(profile_out / "audio-lane"),
                ],
            ),
            TaskSpec(
                name="engraving_playback_tests",
                argv=[
                    str(build_dir / "engraving_playback_tests"),
                    f"--assets={assets}",
                    f"--engraving-data={engraving_data}",
                ],
            ),
            TaskSpec(
                name="cli",
                argv=[
                    py,
                    str(repo_root / "tests/integration/test_cli.py"),
                    "--binary",
                    str(build_dir / "engrave-mcp"),
                    "--resources",
                    str(assets),
                    "--soundfont",
                    str(sine),
                    "--output",
                    str(profile_out / "cli"),
                ],
            ),
            TaskSpec(
                name="transport",
                argv=[
                    py,
                    str(repo_root / "tests/integration/test_transport.py"),
                    str(build_dir / "engrave-mcp"),
                    str(profile_out / "transport.json"),
                ],
            ),
            TaskSpec(name="staging_test", argv=[str(build_dir / "staging_test")]),
            TaskSpec(name="registry_test", argv=[str(build_dir / "registry_test")]),
            TaskSpec(
                name="publication_test",
                argv=[str(build_dir / "publication_test"), str(profile_out / "publication")],
            ),
            TaskSpec(
                name="mpe_tests",
                argv=[
                    str(build_dir / "mpe_tests"),
                    f"--assets={assets}",
                    f"--engraving-data={engraving_data}",
                ],
            ),
        ]
    )
    return tasks


def tsan_tasks(
    repo_root: Path,
    build_dir: Path,
    profile_out: Path,
    *,
    assets: Path,
    sine: Path,
    sine_alt: Path,
    fonts: Path,
    python_exe: str | None = None,
) -> list[TaskSpec]:
    py = python_exe or sys.executable
    data = repo_root / "vendor/engrave/tests/data/inputs"
    tasks: list[TaskSpec] = []

    for shard in range(OUTPUT_SHARDS):
        tasks.append(
            TaskSpec(
                name=f"engrave_output_test-shard{shard}",
                argv=[
                    str(build_dir / "engrave_output_test"),
                    *(f"--filter={pattern}" for pattern in TSAN_OUTPUT_FILTERS),
                    f"--assets={assets}",
                    f"--corpus={data / 'golden'}",
                    f"--corpus={data / 'audio'}",
                    f"--soundfont={sine}",
                    f"--soundfont={sine_alt}",
                    f"--native-fonts={fonts}",
                ],
                env={"TEST_TOTAL_SHARDS": str(OUTPUT_SHARDS), "TEST_SHARD_INDEX": str(shard)},
            )
        )

    tasks.extend(
        [
            TaskSpec(
                name="host_api",
                argv=[
                    py,
                    str(repo_root / "tests/integration/test_host_api.py"),
                    "--binary",
                    str(build_dir / "host_api_test"),
                    "--resources",
                    str(assets),
                    "--soundfont",
                    str(sine),
                    "--replacement-soundfont",
                    str(sine),
                    "--output",
                    str(profile_out / "host-api"),
                    "--shards",
                    str(HOST_API_SHARDS),
                ],
            ),
            TaskSpec(
                name="audio_lane",
                argv=[
                    py,
                    str(repo_root / "tests/integration/test_audio_lane.py"),
                    "--binary",
                    str(build_dir / "engrave-mcp-test"),
                    "--resources",
                    str(assets),
                    "--soundfont",
                    str(sine),
                    "--output",
                    str(profile_out / "audio-lane"),
                ],
            ),
            TaskSpec(
                name="transport",
                argv=[
                    py,
                    str(repo_root / "tests/integration/test_transport.py"),
                    str(build_dir / "engrave-mcp"),
                    str(profile_out / "transport.json"),
                ],
            ),
        ]
    )
    return tasks


def check_sanitizer_reports(reports_dir: Path, prefixes: Sequence[str]) -> list[Path]:
    if not reports_dir.is_dir():
        return []
    found: list[Path] = []
    for prefix in prefixes:
        found.extend(sorted(p for p in reports_dir.glob(f"{prefix}.*") if p.is_file()))
    return found


def _clear_stale_reports(reports_dir: Path, prefixes: Sequence[str]) -> None:
    reports_dir.mkdir(parents=True, exist_ok=True)
    for report in check_sanitizer_reports(reports_dir, prefixes):
        report.unlink(missing_ok=True)


def _dump_failure_log(profile: str, result: TaskResult) -> None:
    if result.log_path is None or not result.log_path.is_file():
        return
    data = result.log_path.read_bytes()
    tail = data[-FAILURE_TAIL_BYTES:].decode("utf-8", errors="replace")
    sys.stderr.write(f"\n--- [{profile}] FAILED {result.name} (exit={result.returncode}, log={result.log_path}) ---\n")
    sys.stderr.write(tail)
    if tail and not tail.endswith("\n"):
        sys.stderr.write("\n")
    sys.stderr.write(f"--- end {result.name} ---\n")
    sys.stderr.flush()


def run_task_pool(
    profile: str,
    tasks: Sequence[TaskSpec],
    *,
    profile_out: Path,
    base_env: dict[str, str],
    jobs: int,
) -> list[TaskResult]:
    logs_dir = profile_out / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)
    print_lock = threading.Lock()

    def execute(task: TaskSpec) -> TaskResult:
        log_path = logs_dir / f"{task.name}.log"
        env = dict(base_env, **task.env)
        if task.use_isolated_tmp:
            work_dir = profile_out / "work" / task.name
            tmp_dir = work_dir / "tmp"
            tmp_dir.mkdir(parents=True, exist_ok=True)
            env["TMPDIR"] = str(tmp_dir)
            env["TMP"] = str(tmp_dir)
            env["TEMP"] = str(tmp_dir)
            cwd = task.cwd or work_dir
        else:
            cwd = task.cwd or profile_out
        t0 = time.perf_counter()
        with log_path.open("wb") as log_file:
            proc = subprocess.run(
                task.argv,
                cwd=cwd,
                env=env,
                stdout=log_file,
                stderr=subprocess.STDOUT,
            )
        elapsed = time.perf_counter() - t0
        result = TaskResult(name=task.name, returncode=proc.returncode, seconds=elapsed, log_path=log_path)
        with print_lock:
            status = "PASS" if proc.returncode == 0 else "FAIL"
            print(f"[{profile}] {status:<4} {task.name:<30} {elapsed:>6.1f}s", flush=True)
            if proc.returncode != 0:
                _dump_failure_log(profile, result)
        return result

    results_by_name: dict[str, TaskResult] = {}
    with ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        future_map = {pool.submit(execute, task): task.name for task in tasks}
        for future in as_completed(future_map):
            res = future.result()
            results_by_name[res.name] = res
    return [results_by_name[task.name] for task in tasks]


def _run_streaming(label: str, argv: list[str], cwd: Path) -> TaskResult:
    print(f"==> {label}: {' '.join(argv)}", flush=True)
    t0 = time.perf_counter()
    rc = subprocess.call(argv, cwd=cwd)
    elapsed = time.perf_counter() - t0
    status = "PASS" if rc == 0 else "FAIL"
    print(f"<== {label}: {status} (exit={rc}, {elapsed:.1f}s)", flush=True)
    return TaskResult(name=label, returncode=rc, seconds=elapsed)


def _generate_sine_alt(repo_root: Path, sine_alt: Path, python_exe: str) -> TaskResult:
    sine_alt.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        python_exe,
        str(repo_root / "vendor/engrave/tests/engrave_testing/make_sine_soundfont.py"),
        "--cycles",
        "44",
        str(sine_alt),
    ]
    return _run_streaming("generate-sine-alt", cmd, repo_root)


def run_release_profile(
    repo_root: Path,
    output_root: Path,
    *,
    build_dir: Path | None,
    jobs: int,
    build_jobs: int | None,
    skip_build: bool,
    quick: bool,
    assets: Path | None,
    soundfont: Path | None,
) -> PhaseSummary:
    t0 = time.perf_counter()
    results: list[TaskResult] = []
    if not skip_build:
        build_res = _run_streaming(
            "release-build",
            build_command(repo_root, "release", RELEASE_BUILD_TARGETS, build_dir=build_dir, build_jobs=build_jobs),
            repo_root,
        )
        results.append(build_res)
        if build_res.returncode != 0:
            return PhaseSummary(profile="release", passed=False, seconds=time.perf_counter() - t0, tasks=results)

    for task in release_tasks(
        repo_root,
        output_root,
        build_dir=build_dir,
        jobs=jobs,
        quick=quick,
        assets=assets,
        soundfont=soundfont,
    ):
        res = _run_streaming(task.name, task.argv, task.cwd or repo_root)
        results.append(res)
    passed = all(r.returncode == 0 for r in results)
    return PhaseSummary(profile="release", passed=passed, seconds=time.perf_counter() - t0, tasks=results)


def run_sanitizer_profile(
    profile: str,
    repo_root: Path,
    output_root: Path,
    *,
    build_dir: Path,
    jobs: int,
    build_jobs: int | None,
    skip_build: bool,
    assets: Path,
) -> PhaseSummary:
    t0 = time.perf_counter()
    profile_out = output_root / profile
    profile_out.mkdir(parents=True, exist_ok=True)
    results: list[TaskResult] = []

    if not skip_build:
        build_res = _run_streaming(
            f"{profile}-build",
            build_command(repo_root, profile, PROFILE_TARGETS[profile], build_dir=build_dir, build_jobs=build_jobs),
            repo_root,
        )
        results.append(build_res)
        if build_res.returncode != 0:
            return PhaseSummary(profile=profile, passed=False, seconds=time.perf_counter() - t0, tasks=results)

    sine = (repo_root / "vendor/engrave/tests/data/engine_audio/sine.sf2").resolve()
    sine_alt = (profile_out / "sine-alt.sf2").resolve()
    fonts = (repo_root / ".pixi/envs/default/fonts").resolve()

    sine_res = _generate_sine_alt(repo_root, sine_alt, sys.executable)
    results.append(sine_res)
    if sine_res.returncode != 0:
        return PhaseSummary(profile=profile, passed=False, seconds=time.perf_counter() - t0, tasks=results)

    reports_dir = (profile_out / "reports").resolve()
    report_prefixes = ("asan", "ubsan") if profile == "asan" else ("tsan",)
    _clear_stale_reports(reports_dir, report_prefixes)

    base_env = os.environ.copy()
    base_env["ENGRAVE_MCP_RESOURCES"] = str(assets.resolve())
    base_env["PYTHONDONTWRITEBYTECODE"] = "1"
    if profile == "asan":
        (profile_out / "mnx-export").mkdir(parents=True, exist_ok=True)
        base_env["ASAN_OPTIONS"] = with_log_path(
            base_env.get("ASAN_OPTIONS"), DEFAULT_ASAN_OPTIONS, reports_dir / "asan"
        )
        base_env["UBSAN_OPTIONS"] = with_log_path(
            base_env.get("UBSAN_OPTIONS"), DEFAULT_UBSAN_OPTIONS, reports_dir / "ubsan"
        )
        tasks = asan_tasks(
            repo_root,
            build_dir.resolve(),
            profile_out.resolve(),
            assets=assets.resolve(),
            sine=sine,
            sine_alt=sine_alt,
            fonts=fonts,
        )
    else:
        base_env["TSAN_OPTIONS"] = with_log_path(
            base_env.get("TSAN_OPTIONS"), DEFAULT_TSAN_OPTIONS, reports_dir / "tsan"
        )
        tasks = tsan_tasks(
            repo_root,
            build_dir.resolve(),
            profile_out.resolve(),
            assets=assets.resolve(),
            sine=sine,
            sine_alt=sine_alt,
            fonts=fonts,
        )

    print(f"==> [{profile}] running {len(tasks)} tasks across {jobs} workers", flush=True)
    pool_results = run_task_pool(profile, tasks, profile_out=profile_out, base_env=base_env, jobs=jobs)
    results.extend(pool_results)

    reports = check_sanitizer_reports(reports_dir, report_prefixes)
    if reports:
        sys.stderr.write(f"\n[{profile}] ERROR: found {len(reports)} sanitizer report file(s):\n")
        for report in reports:
            sys.stderr.write(f"=== {report} ===\n")
            sys.stderr.write(report.read_text(encoding="utf-8", errors="replace"))
            sys.stderr.write("\n")
        sys.stderr.flush()

    passed = all(r.returncode == 0 for r in results) and not reports
    return PhaseSummary(
        profile=profile,
        passed=passed,
        seconds=time.perf_counter() - t0,
        tasks=results,
        sanitizer_reports=reports,
    )


def print_summary(summaries: Sequence[PhaseSummary], total_seconds: float) -> None:
    print("\n=== Milestone Verification Summary ===", flush=True)
    for phase in summaries:
        status = "PASSED" if phase.passed else "FAILED"
        print(f"profile {phase.profile:<8} {status:<6} wall={phase.seconds:>6.1f}s", flush=True)
        for task in phase.tasks:
            t_status = "PASS" if task.returncode == 0 else f"FAIL({task.returncode})"
            print(f"  {task.name:<32} {t_status:<10} {task.seconds:>6.1f}s", flush=True)
        if phase.sanitizer_reports:
            print(f"  sanitizer_reports: {len(phase.sanitizer_reports)} file(s)", flush=True)
    overall = "PASSED" if all(p.passed for p in summaries) else "FAILED"
    print(f"overall: {overall} (wall={total_seconds:.1f}s)", flush=True)


def write_summary_json(output_root: Path, summaries: Sequence[PhaseSummary], total_seconds: float) -> Path:
    output_root.mkdir(parents=True, exist_ok=True)
    payload = {
        "overall": "passed" if all(p.passed for p in summaries) else "failed",
        "total_seconds": round(total_seconds, 3),
        "profiles": [
            {
                "profile": phase.profile,
                "passed": phase.passed,
                "seconds": round(phase.seconds, 3),
                "sanitizer_reports": [str(p) for p in phase.sanitizer_reports],
                "tasks": [
                    {
                        "name": t.name,
                        "returncode": t.returncode,
                        "seconds": round(t.seconds, 3),
                        "log_path": str(t.log_path) if t.log_path is not None else None,
                    }
                    for t in phase.tasks
                ],
            }
            for phase in summaries
        ],
    }
    summary_path = output_root / "summary.json"
    summary_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
    return summary_path


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument(
        "--profiles",
        type=str,
        default=None,
        help="Comma-separated subset of release,asan,tsan (default: release on Windows; release,asan,tsan on Linux)",
    )
    parser.add_argument(
        "--output-root",
        type=Path,
        default=REPO_ROOT / "notes/runs/milestone",
        help="Root directory for logs, artifacts, and reports (default: notes/runs/milestone)",
    )
    parser.add_argument(
        "--build-dir",
        type=Path,
        default=None,
        help="Override build directory for a single selected profile",
    )
    parser.add_argument(
        "-j",
        "--jobs",
        type=int,
        default=default_jobs(),
        help="Worker count for parallel test pools (default: min(12, max(4, CPU count)))",
    )
    parser.add_argument(
        "--build-jobs",
        type=int,
        default=None,
        help="Optional -j value passed through to scripts/bbuild.py",
    )
    build_mode = parser.add_mutually_exclusive_group()
    build_mode.add_argument(
        "--build-only", action="store_true", help="Build all targets for the selected profiles and exit"
    )
    build_mode.add_argument(
        "--skip-build",
        action="store_true",
        help="Skip scripts/bbuild.py and use existing binaries in build/<profile> or --build-dir",
    )
    parser.add_argument(
        "--quick",
        action="store_true",
        help="Pass --quick to tests/engine_gate.py in the release profile",
    )
    parser.add_argument(
        "--assets",
        type=Path,
        default=None,
        help="Override runtime assets directory (default: .runtime/assets)",
    )
    parser.add_argument(
        "--soundfont",
        type=Path,
        default=None,
        help="Optional SoundFont override for the release profile",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    try:
        profiles = parse_profiles(args.profiles)
    except ValueError as exc:
        parser.error(str(exc))

    if args.jobs < 1:
        parser.error("--jobs must be at least 1")
    if args.build_jobs is not None and args.build_jobs < 1:
        parser.error("--build-jobs must be at least 1")
    if args.build_dir is not None and len(profiles) > 1:
        parser.error("--build-dir may only be used when a single profile is selected")
    if sys.platform == "win32" and any(p in ("asan", "tsan") for p in profiles):
        parser.error("asan and tsan profiles are supported on Linux only")

    if args.build_only:
        for profile in profiles:
            command = build_command(
                REPO_ROOT, profile, PROFILE_TARGETS[profile], build_dir=args.build_dir, build_jobs=args.build_jobs
            )
            if code := subprocess.call(command, cwd=REPO_ROOT):
                return code
        return 0

    output_root = args.output_root.resolve()
    output_root.mkdir(parents=True, exist_ok=True)
    default_assets = (args.assets or (REPO_ROOT / ".runtime/assets")).resolve()

    total_t0 = time.perf_counter()
    summaries: list[PhaseSummary] = []

    for profile in profiles:
        if profile == "release":
            summaries.append(
                run_release_profile(
                    REPO_ROOT,
                    output_root,
                    build_dir=args.build_dir.resolve() if args.build_dir is not None else None,
                    jobs=args.jobs,
                    build_jobs=args.build_jobs,
                    skip_build=args.skip_build,
                    quick=args.quick,
                    assets=args.assets.resolve() if args.assets is not None else None,
                    soundfont=args.soundfont.resolve() if args.soundfont is not None else None,
                )
            )
        else:
            profile_build_dir = (
                args.build_dir.resolve() if args.build_dir is not None else (REPO_ROOT / "build" / profile).resolve()
            )
            summaries.append(
                run_sanitizer_profile(
                    profile,
                    REPO_ROOT,
                    output_root,
                    build_dir=profile_build_dir,
                    jobs=args.jobs,
                    build_jobs=args.build_jobs,
                    skip_build=args.skip_build,
                    assets=default_assets,
                )
            )

    total_seconds = time.perf_counter() - total_t0
    print_summary(summaries, total_seconds)
    write_summary_json(output_root, summaries, total_seconds)
    return 0 if all(p.passed for p in summaries) else 1


if __name__ == "__main__":
    raise SystemExit(main())
