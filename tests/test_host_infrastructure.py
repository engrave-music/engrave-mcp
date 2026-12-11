"""Regression checks for staged formatting, hook installation, wrappers and benchmark evidence."""

import contextlib
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))

import bench_steady_state as bench  # noqa: E402
import format as formatter  # noqa: E402


class HostInfrastructureTests(unittest.TestCase):
    def test_staged_formatting_uses_index_even_if_worktree_is_clean_or_missing(self):
        with tempfile.TemporaryDirectory() as directory, contextlib.chdir(directory):
            subprocess.run(["git", "init", "-q"], check=True)
            path = Path("partially staged.py")
            path.write_bytes(b"x=1\n")
            subprocess.run(["git", "add", "--", str(path)], check=True)
            path.write_bytes(b"x = 1\n")
            self.assertEqual(formatter.check_staged(), 1)
            self.assertEqual(path.read_bytes(), b"x = 1\n")
            self.assertEqual(subprocess.check_output(["git", "show", ":" + str(path)]), b"x=1\n")
            subprocess.run(["git", "add", "--", str(path)], check=True)
            path.unlink()
            self.assertEqual(formatter.check_staged(), 0)
            self.assertFalse(path.exists())

    def test_installed_hook_mode(self):
        with tempfile.TemporaryDirectory() as directory, contextlib.chdir(directory):
            root = Path.cwd()
            engine = root / "vendor/engrave"
            for repo in (root, engine):
                subprocess.run(["git", "init", "-q", str(repo)], check=True)
            for src in (root / "hooks/pre-commit", engine / "tools/pre-commit"):
                src.parent.mkdir()
                src.write_text("#!/bin/sh\nexit 0\n")
                src.chmod(0o644)
            subprocess.run([sys.executable, str(ROOT / "scripts/setup_hooks.py")], check=True)
            hook = root / ".git/hooks/pre-commit"
            self.assertTrue(hook.is_file())
            if os.name == "posix":
                self.assertEqual(hook.stat().st_mode & 0o777, 0o755)

    def test_wrappers_reject_other_engine_before_bootstrap(self):
        commands = []
        if bash := shutil.which("bash"):
            commands.append([bash, "scripts/build-native.sh", "1", "build/release", "scripts"])
        if pwsh := shutil.which("pwsh"):
            commands.append([pwsh, "-NoProfile", "-File", "scripts/build-native.ps1", "-EngineSource", "scripts"])
        for cmd in commands:
            with self.subTest(cmd=cmd):
                result = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("MODULE.bazel pins vendor/engrave", result.stderr)

    def test_parity_detects_truncation_and_same_size_changes(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "page.svg"

            def arm(content):
                path.write_bytes(content)
                info = bench._verify_export_artifacts(
                    {"artifacts": [{"path": str(path), "size": len(content)}]},
                    "svg",
                    expected_path=path.parent,
                    is_dir=True,
                )
                return {"export_artifacts": {"sample.svg": info}}

            original = arm(b"x" * 8192)
            bench._assert_round_artifact_parity(original, arm(b"x" * 8192), "round")
            for content in (b"x", b"y" * 8192):
                with self.assertRaisesRegex(RuntimeError, "artifact .* mismatch"):
                    bench._assert_round_artifact_parity(original, arm(content), "round")

    def test_binary_provenance_uses_host_stamp_or_explicit_override(self):
        for version, override, expected in [
            ("engrave-mcp 0.1.0", None, None),
            ("engrave-mcp 0.1.0 (engine commit abc1234)", None, None),
            ("engrave-mcp 0.1.0+gabc1234", None, "abc1234"),
            ("engrave-mcp 0.1.0 (commit abc1234)", None, "abc1234"),
            ("engrave-mcp 0.1.0\nengine commit abc1234", None, None),
            ("engrave-mcp 0.1.0 (commit abc1234)", "override", "override"),
        ]:
            with (
                self.subTest(version=version, override=override),
                patch.object(bench, "_binary_version", return_value=version),
            ):
                self.assertEqual(bench._binary_metadata(Path(__file__), "A", override)["commit"], expected)


if __name__ == "__main__":
    unittest.main()
