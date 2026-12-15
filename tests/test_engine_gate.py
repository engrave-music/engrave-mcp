"""The host wrapper dispatches both argparse spellings to the requested fork.

It also selects this project's Pixi environment and Bazel caches unless the
caller chose them.
"""

import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import engine_gate

WRAPPER = Path(__file__).with_name("engine_gate.py")
PROJECT_ROOT = Path(__file__).resolve().parents[1]
HOST_MANIFEST = str(PROJECT_ROOT / "pixi.toml")
HOST_REPO_CACHE = str(PROJECT_ROOT / "build/.bazel_repo_cache")
HOST_DISK_CACHE = str(PROJECT_ROOT / "build/.bazel_disk_cache")


class EngineGateDispatch(unittest.TestCase):
    def dispatch(self, args):
        with patch.object(engine_gate.subprocess, "call", return_value=0) as call:
            self.assertEqual(engine_gate.main(args, PROJECT_ROOT), 0)
        commands = [entry.args[0] for entry in call.call_args_list]
        self.assertEqual(len(commands), 2)
        self.assertIn("--host-only", commands[0])
        self.assertIn("--check", commands[0])
        return commands[1][2:]

    def test_pinned_engine_checked_once_per_gate(self):
        for args, action, expected_targets, expect_skip_module_deps in [
            ([], "build", ["engine_tests"], True),
            (["--skip-build"], "module-deps", [], True),
            (["--goldens-only"], "build", ["engrave_output_probe", "semantic_dump"], False),
            (["--goldens-only", "--skip-build"], "module-deps", [], False),
            (["--unit"], "build", ["engrave_core_tests"], True),
            (["--unit", "--filter", "EditResult*"], "build", ["engrave_core_tests"], True),
            (["--unit", "--skip-build"], "module-deps", [], True),
        ]:
            with self.subTest(args=args), patch.object(engine_gate.subprocess, "call", return_value=0) as call:
                self.assertEqual(engine_gate.main(args, PROJECT_ROOT), 0)
                preflight, gate = [entry.args[0] for entry in call.call_args_list]
                self.assertIn(action, preflight)
                self.assertIn("--check", preflight)
                self.assertNotIn("--host-only", preflight)
                for target in expected_targets:
                    self.assertIn(target, preflight)
                if "--unit" in args:
                    self.assertNotIn("engine_tests", preflight)
                    self.assertNotIn("--soundfont", gate)
                self.assertIn("--skip-build", gate)
                self.assertEqual("--skip-module-deps" in gate, expect_skip_module_deps)

    def test_refresh_deps_forwarded_to_bbuild_only(self):
        for flag in ("--refresh-deps", "--sync-deps"):
            with (
                self.subTest(flag=flag),
                patch.object(engine_gate.subprocess, "call", return_value=0) as call,
            ):
                self.assertEqual(engine_gate.main(["--unit", flag, "--filter", "EditResult*"], PROJECT_ROOT), 0)
                preflight, gate = [entry.args[0] for entry in call.call_args_list]
                self.assertIn("--refresh-deps", preflight)
                self.assertNotIn("--check", preflight)
                self.assertIn("engrave_core_tests", preflight)
                self.assertIn("--skip-module-deps", gate)
                self.assertIn("--unit", gate)
                self.assertIn("--filter", gate)
                self.assertIn("EditResult*", gate)
                self.assertNotIn(flag, gate)

    def test_engine_source_forms(self):
        with tempfile.TemporaryDirectory(prefix="fork with spaces ") as directory:
            root = Path(directory)
            (root / "tests").mkdir()
            (root / "tests/gate.py").write_text("import json, sys; print(json.dumps(sys.argv[1:]))", encoding="utf8")
            for source_args in (["--engine-source", str(root)], ["--engine-source=" + str(root)]):
                with self.subTest(args=source_args):
                    args = [*source_args, "--output", "unchanged", "--no-audio", "--goldens-only"]
                    self.assertEqual(
                        self.dispatch(args),
                        [
                            "--pixi-manifest",
                            HOST_MANIFEST,
                            "--repo-cache",
                            HOST_REPO_CACHE,
                            "--disk-cache",
                            HOST_DISK_CACHE,
                            *args,
                        ],
                    )
            for manifest_args in (["--pixi-manifest", "other.toml"], ["--pixi-manifest=other.toml"]):
                with self.subTest(args=manifest_args):
                    args = ["--engine-source", str(root), *manifest_args]
                    self.assertEqual(
                        self.dispatch(args),
                        ["--repo-cache", HOST_REPO_CACHE, "--disk-cache", HOST_DISK_CACHE, *args],
                    )
            for cache_args in (
                ["--repo-cache", "other-repo", "--disk-cache", "other-disk"],
                ["--repo-cache=other-repo", "--disk-cache=other-disk"],
            ):
                with self.subTest(args=cache_args):
                    args = ["--engine-source", str(root), "--pixi-manifest=other.toml", *cache_args]
                    self.assertEqual(self.dispatch(args), args)


if __name__ == "__main__":
    unittest.main()
