"""Unit tests for scripts/verify_milestone.py, lane_runner defaults/schedule, and engine_gate defaults."""

from __future__ import annotations

import importlib.util
import subprocess
import sys
import tempfile
import unittest
from dataclasses import replace
from pathlib import Path
from unittest.mock import patch

REPO_ROOT = Path(__file__).resolve().parents[1]
SCRIPTS_DIR = REPO_ROOT / "scripts"
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import bbuild  # noqa: E402
import verify_milestone as vm  # noqa: E402
from engrave_mcp_testing import lane_runner  # noqa: E402


def _load_engine_gate():
    spec = importlib.util.spec_from_file_location("engine_gate_mod", REPO_ROOT / "tests/engine_gate.py")
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class ProfileParsingTests(unittest.TestCase):
    def test_default_profiles_by_platform(self) -> None:
        self.assertEqual(vm.default_profiles("win32"), ["release"])
        self.assertEqual(vm.default_profiles("linux"), ["release", "asan", "tsan"])
        self.assertEqual(vm.parse_profiles(None, "win32"), ["release"])
        self.assertEqual(vm.parse_profiles(None, "linux"), ["release", "asan", "tsan"])

    def test_parse_profiles_subset_and_dedup(self) -> None:
        self.assertEqual(vm.parse_profiles("asan,tsan,asan"), ["asan", "tsan"])
        self.assertEqual(vm.parse_profiles(" release , tsan "), ["release", "tsan"])

    def test_parse_profiles_rejects_invalid_and_empty(self) -> None:
        with self.assertRaises(ValueError):
            vm.parse_profiles("")
        with self.assertRaises(ValueError):
            vm.parse_profiles(" , ")
        with self.assertRaises(ValueError):
            vm.parse_profiles("release,bogus")

    def test_default_jobs_clamping(self) -> None:
        self.assertEqual(vm.default_jobs(1), 4)
        self.assertEqual(vm.default_jobs(4), 4)
        self.assertEqual(vm.default_jobs(8), 8)
        self.assertEqual(vm.default_jobs(32), 12)

    def test_cli_defaults(self) -> None:
        args = vm.build_parser().parse_args([])
        self.assertIsNone(args.profiles)
        self.assertEqual(args.output_root, REPO_ROOT / "notes/runs/milestone")
        self.assertIsNone(args.build_dir)
        self.assertFalse(args.skip_build)
        self.assertFalse(args.quick)
        self.assertGreaterEqual(args.jobs, 4)
        self.assertLessEqual(args.jobs, 12)


class TaskGenerationTests(unittest.TestCase):
    def test_ci_build_only_uses_the_sanitizer_target_inventory(self):
        with patch.object(vm.sys, "platform", "linux"), patch.object(vm.subprocess, "call", return_value=0) as run:
            self.assertEqual(vm.main(["--build-only", "--profiles", "asan,tsan", "--build-jobs", "4"]), 0)
            for call, profile in zip(run.call_args_list, ("asan", "tsan"), strict=True):
                self.assertEqual(
                    call.args[0], vm.build_command(REPO_ROOT, profile, vm.PROFILE_TARGETS[profile], build_jobs=4)
                )

    def test_release_build_and_tasks(self) -> None:
        out = Path("/tmp/milestone")
        build_cmd = vm.build_command(
            REPO_ROOT,
            "release",
            vm.RELEASE_BUILD_TARGETS,
            build_jobs=6,
            python_exe="python",
        )
        self.assertEqual(
            build_cmd,
            [
                "python",
                str(REPO_ROOT / "scripts/bbuild.py"),
                "--profile",
                "release",
                "-j",
                "6",
                "build",
                "all_binaries",
            ],
        )

        tasks = vm.release_tasks(REPO_ROOT, out, jobs=8, quick=True, python_exe="python")
        self.assertEqual([t.name for t in tasks], ["release-gate", "release-lanes"])
        self.assertIn("--skip-build", tasks[0].argv)
        self.assertIn("--quick", tasks[0].argv)
        self.assertIn("-J", tasks[0].argv)
        self.assertIn(str(out / "release-gate"), tasks[0].argv)
        self.assertIn("--no-build", tasks[1].argv)
        self.assertIn("-j", tasks[1].argv)
        self.assertIn(str(out / "release-lanes"), tasks[1].argv)

    def test_asan_tasks_cover_all_suites_and_8_output_shards(self) -> None:
        build_dir = Path("/tmp/build/asan")
        profile_out = Path("/tmp/out/asan")
        tasks = vm.asan_tasks(
            REPO_ROOT,
            build_dir,
            profile_out,
            assets=Path("/tmp/assets"),
            sine=Path("/tmp/sine.sf2"),
            sine_alt=Path("/tmp/sine-alt.sf2"),
            fonts=Path("/tmp/fonts"),
            python_exe="python",
        )
        by_name = {t.name: t for t in tasks}

        output_shards = [t for t in tasks if t.name.startswith("engrave_output_test-shard")]
        self.assertEqual(len(output_shards), 8)
        self.assertEqual(
            [(t.env["TEST_TOTAL_SHARDS"], t.env["TEST_SHARD_INDEX"]) for t in output_shards],
            [("8", str(i)) for i in range(8)],
        )

        core_shards = [t for t in tasks if t.name.startswith("engrave_core_tests-shard")]
        self.assertEqual(len(core_shards), 4)
        self.assertEqual(
            [(t.env["TEST_TOTAL_SHARDS"], t.env["TEST_SHARD_INDEX"]) for t in core_shards],
            [("4", str(i)) for i in range(4)],
        )

        expected_singles = {
            "staging_test",
            "registry_test",
            "publication_test",
            "mpe_tests",
            "engraving_playback_tests",
            "host_api",
            "cli",
            "transport",
            "audio_lane",
        }
        self.assertTrue(expected_singles <= set(by_name))
        self.assertIn("--shards", by_name["host_api"].argv)
        shards_idx = by_name["host_api"].argv.index("--shards")
        self.assertEqual(by_name["host_api"].argv[shards_idx + 1], "4")

        # Every ASan build target resolves cleanly in scripts/bbuild.py.
        labels = bbuild.resolve_targets(list(vm.ASAN_BUILD_TARGETS))
        self.assertIn("@engrave//:engraving_playback_tests", labels)
        self.assertIn("@engrave//:mpe_tests", labels)
        self.assertIn("//:publication_test", labels)

    def test_tsan_tasks_cover_8_filtered_output_shards(self) -> None:
        tasks = vm.tsan_tasks(
            REPO_ROOT,
            Path("/tmp/build/tsan"),
            Path("/tmp/out/tsan"),
            assets=Path("/tmp/assets"),
            sine=Path("/tmp/sine.sf2"),
            sine_alt=Path("/tmp/sine-alt.sf2"),
            fonts=Path("/tmp/fonts"),
            python_exe="python",
        )
        by_name = {t.name: t for t in tasks}
        output_shards = [t for t in tasks if t.name.startswith("engrave_output_test-shard")]
        self.assertEqual(len(output_shards), 8)
        for idx, task in enumerate(output_shards):
            self.assertEqual(task.env["TEST_TOTAL_SHARDS"], "8")
            self.assertEqual(task.env["TEST_SHARD_INDEX"], str(idx))
            for pattern in vm.TSAN_OUTPUT_FILTERS:
                self.assertIn(f"--filter={pattern}", task.argv)
        self.assertEqual(set(by_name) - {t.name for t in output_shards}, {"host_api", "audio_lane", "transport"})
        shards_idx = by_name["host_api"].argv.index("--shards")
        self.assertEqual(by_name["host_api"].argv[shards_idx + 1], "4")


class SanitizerHelpersTests(unittest.TestCase):
    def test_with_log_path_replaces_existing_and_preserves_other_flags(self) -> None:
        log_path = Path("/tmp/reports/asan")
        merged = vm.with_log_path(
            "detect_leaks=1:log_path=/old/path:halt_on_error=1", vm.DEFAULT_ASAN_OPTIONS, log_path
        )
        self.assertEqual(merged, f"detect_leaks=1:halt_on_error=1:log_path={log_path}")
        fallback = vm.with_log_path(None, vm.DEFAULT_TSAN_OPTIONS, Path("/tmp/reports/tsan"))
        self.assertEqual(fallback, f"{vm.DEFAULT_TSAN_OPTIONS}:log_path={Path('/tmp/reports/tsan')}")

    def test_check_sanitizer_reports(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            reports_dir = Path(tmp)
            self.assertEqual(vm.check_sanitizer_reports(reports_dir, ("asan", "ubsan")), [])
            (reports_dir / "unrelated.txt").write_text("ok", encoding="utf-8")
            (reports_dir / "ubsan.22").write_text("ubsan issue", encoding="utf-8")
            (reports_dir / "asan.11").write_text("asan issue", encoding="utf-8")
            found = vm.check_sanitizer_reports(reports_dir, ("asan", "ubsan"))
            self.assertEqual([p.name for p in found], ["asan.11", "ubsan.22"])

    def test_run_task_pool_isolated_tmp_and_failure_reporting(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            profile_out = Path(tmp)
            tasks = [
                vm.TaskSpec(
                    name="ok_a",
                    argv=[sys.executable, "-c", "import os; print(os.environ['TMPDIR'])"],
                ),
                vm.TaskSpec(
                    name="ok_b",
                    argv=[sys.executable, "-c", "import os; print(os.environ['TMPDIR'])"],
                ),
                vm.TaskSpec(
                    name="fail_c",
                    argv=[sys.executable, "-c", "import sys; print('boom'); sys.exit(3)"],
                ),
            ]
            results = vm.run_task_pool("asan", tasks, profile_out=profile_out, base_env={}, jobs=3)
            self.assertEqual([(r.name, r.returncode) for r in results], [("ok_a", 0), ("ok_b", 0), ("fail_c", 3)])
            assert results[0].log_path is not None and results[1].log_path is not None
            tmp_a = results[0].log_path.read_text(encoding="utf-8").strip()
            tmp_b = results[1].log_path.read_text(encoding="utf-8").strip()
            self.assertNotEqual(tmp_a, tmp_b)
            self.assertIn("ok_a", tmp_a)
            self.assertIn("ok_b", tmp_b)


class LaneRunnerAndEngineGateDefaultsTests(unittest.TestCase):
    def test_lane_schedule_minimizes_exclusive_tail(self) -> None:
        for lane in ("async_session", "live_export", "live_audio_parity"):
            self.assertIn(lane, lane_runner.DEFAULT_LANES)
            self.assertNotIn(lane, lane_runner.EXCLUSIVE_LANES)
        for lane in ("live_publication_cancel", "live_audio"):
            self.assertIn(lane, lane_runner.DEFAULT_LANES)
            self.assertIn(lane, lane_runner.EXCLUSIVE_LANES)

    def test_ci_and_milestone_groups_cover_release_checks(self):
        expected = {"async_session", "audio_budget", "live_export", "live_publication_cancel", "staging_test"}
        for group in lane_runner.LANE_GROUPS.values():
            self.assertTrue(expected <= set(group))
            self.assertEqual("publication_test" in group, sys.platform.startswith("linux"))
        ci = lane_runner.LANE_GROUPS["ci"]
        self.assertNotIn("live_audio_parity", ci)
        self.assertNotIn("live_audio", ci)
        self.assertTrue({"engrave-mcp-test", "staging_test", "registry_dump"} <= lane_runner.required_binaries(ci))
        task = vm.release_tasks(REPO_ROOT, REPO_ROOT / "out")[-1]
        self.assertEqual(task.argv[task.argv.index("--group") + 1], "milestone")

    def test_output_directories_preserve_named_outputs_and_isolate_tagged_and_default_runs(self):
        with tempfile.TemporaryDirectory() as temp, patch.object(lane_runner, "DEFAULT_OUTPUT", Path(temp)):
            root = Path(temp).resolve()
            self.assertEqual(lane_runner.run_output_directory(root, None), root)
            runs = [lane_runner.run_output_directory(None, None) for _ in range(2)]
            runs.extend(lane_runner.run_output_directory(root, "rerun") for _ in range(2))
            self.assertEqual(len(set(runs)), 4)
            self.assertTrue(all(run.is_dir() and run.parent == root for run in runs))
            self.assertTrue(all("rerun" in run.name for run in runs[2:]))

    def test_lane_commands_pass_expected_phases(self) -> None:
        ctx = lane_runner.LaneContext(
            repo_root=REPO_ROOT,
            build_dir=REPO_ROOT / "build/release",
            engine_source=lane_runner.DEFAULT_ENGINE_SOURCE,
            assets=lane_runner.DEFAULT_ASSETS,
            soundfont=lane_runner.DEFAULT_SOUNDFONT,
            output=lane_runner.DEFAULT_OUTPUT,
            testcwd=lane_runner.DEFAULT_OUTPUT / "cwd",
            exe_suffix="",
        )
        incremental = lane_runner.LANES_BY_NAME["bazel_incremental"].build(replace(ctx, profile="debug"))[0]
        self.assertEqual(incremental.argv[incremental.argv.index("--profile") + 1], "debug")
        export_step = lane_runner.LANES_BY_NAME["live_export"].build(ctx)[0]
        assert isinstance(export_step, lane_runner.Command)
        self.assertEqual(export_step.argv[-4:-2], ["--phase", "main"])

        parity_step = lane_runner.LANES_BY_NAME["live_audio_parity"].build(ctx)[0]
        assert isinstance(parity_step, lane_runner.Command)
        self.assertEqual(parity_step.argv[-4:-2], ["--phase", "parity"])

        timing_step = lane_runner.LANES_BY_NAME["live_audio"].build(ctx)[0]
        assert isinstance(timing_step, lane_runner.Command)
        self.assertEqual(timing_step.argv[-4:-2], ["--phase", "timing"])

        cancel_step = lane_runner.LANES_BY_NAME["live_publication_cancel"].build(ctx)[0]
        assert isinstance(cancel_step, lane_runner.Command)
        self.assertTrue(cancel_step.argv[1].endswith("test_live_publication_cancel.py"))

    def test_lane_runner_defaults_and_list_lanes(self) -> None:
        self.assertEqual(lane_runner.DEFAULT_ENGINE_SOURCE, REPO_ROOT / "vendor/engrave")
        self.assertEqual(lane_runner.DEFAULT_ASSETS, REPO_ROOT / ".runtime/assets")
        self.assertEqual(lane_runner.DEFAULT_SOUNDFONT, REPO_ROOT / "vendor/engrave/tests/data/engine_audio/sine.sf2")
        self.assertEqual(lane_runner.DEFAULT_OUTPUT, REPO_ROOT / "notes/runs/host-lanes")
        res = subprocess.run(
            [sys.executable, str(REPO_ROOT / "tests/run_lanes.py"), "--list-lanes"],
            capture_output=True,
            text=True,
            check=True,
        )
        self.assertIn("parallel: async_session", res.stdout)
        self.assertIn("parallel: live_export", res.stdout)
        self.assertIn("parallel: live_audio_parity", res.stdout)
        self.assertIn("exclusive: live_publication_cancel", res.stdout)
        self.assertIn("exclusive: live_audio", res.stdout)

    def test_engine_gate_submodule_defaults_and_no_audio(self) -> None:
        eg = _load_engine_gate()
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp)
            (project / "vendor/engrave").mkdir(parents=True)
            sf = project / ".runtime/soundfonts/FluidR3Mono_GM.sf3"
            sf.parent.mkdir(parents=True)
            sf.write_bytes(b"sf3")

            _, prefix, needs_build = eg.resolve_dispatch_prefix(["--skip-build"], project, now="20260101-000000")
            self.assertFalse(needs_build)
            self.assertIn("--assets", prefix)
            self.assertIn(str(project / ".runtime/assets"), prefix)
            self.assertIn("--soundfont", prefix)
            self.assertIn(str(sf), prefix)
            self.assertIn("--output", prefix)
            self.assertIn(str(project / "notes/runs/engine-gate-20260101-000000"), prefix)

            _, no_audio_prefix, _ = eg.resolve_dispatch_prefix(
                ["--skip-build", "--no-audio", "--output", "custom-out"], project, now="20260101-000000"
            )
            self.assertNotIn("--soundfont", no_audio_prefix)
            self.assertNotIn("--output", no_audio_prefix)
            self.assertIn("--assets", no_audio_prefix)


if __name__ == "__main__":
    unittest.main()
