"""Unit tests for scoped clice lint locking, CRLF safety, file accounting, and module detection."""

from __future__ import annotations

import argparse
import contextlib
import importlib.util
import io
import json
import subprocess
import sys
import tempfile
import threading
import time
import tomllib
import unittest
from pathlib import Path
from unittest.mock import patch

REPO_ROOT = Path(__file__).resolve().parents[1]
SCRIPTS_DIR = REPO_ROOT / "scripts"
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))


def _load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


clice_common = _load_module("clice_common_under_test", SCRIPTS_DIR / "_clice_common.py")
lint_mod = _load_module("lint_under_test", SCRIPTS_DIR / "lint.py")

ENGINE_TOOLS_DIR = REPO_ROOT / "vendor/engrave/tools"
if str(ENGINE_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(ENGINE_TOOLS_DIR))
engine_lint_mod = _load_module("engine_lint_under_test", ENGINE_TOOLS_DIR / "lint.py")


class LintScopedCliceTests(unittest.TestCase):
    def test_changed_files_from_merge_base_include_index_and_worktree(self):
        with tempfile.TemporaryDirectory() as directory, contextlib.chdir(directory):

            def git(*args):
                return subprocess.check_output(["git", *args])

            root = Path.cwd()
            git("init", "-q")
            for name in ("unchanged.cpp", "deleted.cpp", "edited.cpp", "renamed.cpp"):
                Path(name).write_text(name)
            git("add", ".")
            git("-c", "user.name=Test", "-c", "user.email=test@example.com", "commit", "-qm", "base")
            git("branch", "lint-base")
            git("mv", "renamed.cpp", "with space.cpp")
            git("rm", "-q", "deleted.cpp")
            git("-c", "user.name=Test", "-c", "user.email=test@example.com", "commit", "-qm", "rename")
            Path("edited.cpp").write_text("modified")
            Path("added.cppm").touch()
            git("add", "added.cppm")
            self.assertEqual(
                set(lint_mod.changed_files(root, "lint-base", [Path(".")])),
                {root / "with space.cpp", root / "edited.cpp", root / "added.cppm"},
            )
            self.assertEqual(lint_mod.changed_files(root, "lint-base", [Path("unchanged.cpp")]), [])
            (root / "sub").mkdir()
            with contextlib.chdir(root / "sub"):
                self.assertEqual(
                    lint_mod.changed_files(root, "lint-base", [Path("../added.cppm")]), [root / "added.cppm"]
                )
            with self.assertRaises(subprocess.CalledProcessError):
                lint_mod.changed_files(root, "missing-ref", [Path(".")])

    def test_directive_detection_handles_strings_comments_and_raw_strings(self) -> None:
        cases = [
            ('const char *s = "/*";\nimport loia.core;\nint f() { return 0; }\n', True),
            ('const char *s = "/*";\nexport module engrave.demo;\n', True),
            (
                'const char *s = R"delim(\nimport fake.mod;\nexport module fake;\n)delim";\nint f() { return 0; }\n',
                False,
            ),
            ("/*\nimport commented.mod;\nexport module commented;\n*/\nint f() { return 0; }\n", False),
            ("// import line.comment;\nint f() { return 0; }\n", False),
            ("module;\n#include <errno.h>\nexport module demo.gmf;\n", True),
        ]
        for text, expected in cases:
            with self.subTest(text=text[:30]):
                self.assertEqual(clice_common.text_uses_cpp_modules(text), expected)
                self.assertEqual(
                    bool(
                        engine_lint_mod._CPP_MODULE_DIRECTIVE_RE.search(
                            engine_lint_mod._strip_cpp_comments_and_strings(text)
                        )
                    ),
                    expected,
                )

    def test_scoped_config_preserves_crlf_and_cleans_stale_markers(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            ws = Path(directory).resolve()
            compdb_dir = ws / "tmp_db"
            compdb_dir.mkdir()
            clice_dir = ws / ".clice"
            clice_dir.mkdir()
            local_toml = clice_dir / "clice.local.toml"

            # Existing CRLF file WITH trailing CRLF + a stale marker left by a crashed run.
            user_crlf = b'poll_seconds = 0\r\n\r\n[[rules]]\r\npatterns = ["custom/**"]\r\nlint = false\r\n'
            stale = (
                b"# BEGIN ENGRAVE_SCOPED_LINT 99999_deadbeef\n"
                b'[[rules]]\nconfiguration = "__stale"\n'
                b"# END ENGRAVE_SCOPED_LINT 99999_deadbeef\n"
            )
            local_toml.write_bytes(user_crlf + stale)

            with clice_common.scoped_clice_lint_config(ws, compdb_dir, ["mods/other.cppm"]) as cfg_tag:
                during = local_toml.read_bytes()
                self.assertIn(b"poll_seconds = 0\r\n", during)
                self.assertNotIn(b"99999_deadbeef", during)
                parsed = tomllib.loads(during.decode("utf-8"))
                self.assertEqual(parsed["poll_seconds"], 0)
                tags = [r.get("configuration") for r in parsed.get("rules", []) if r.get("configuration")]
                self.assertIn(cfg_tag, tags)

            self.assertEqual(local_toml.read_bytes(), user_crlf)

            # Also verify CRLF file WITHOUT trailing newline is preserved byte-for-byte.
            no_trailing_nl = b"poll_seconds = 5\r\n# trailing comment"
            local_toml.write_bytes(no_trailing_nl)
            with clice_common.scoped_clice_lint_config(ws, compdb_dir, []):
                parsed = tomllib.loads(local_toml.read_bytes().decode("utf-8"))
                self.assertEqual(parsed["poll_seconds"], 5)
            self.assertEqual(local_toml.read_bytes(), no_trailing_nl)

    def test_scoped_config_preserves_user_edits_and_unlinks_when_absent_originally(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            ws = Path(directory).resolve()
            compdb_dir = ws / "tmp_db"
            compdb_dir.mkdir()
            local_toml = ws / ".clice/clice.local.toml"

            # Absent originally -> removed cleanly on exit.
            with clice_common.scoped_clice_lint_config(ws, compdb_dir, []):
                self.assertTrue(local_toml.is_file())
            self.assertFalse(local_toml.exists())

            # User edit made while block is active survives cleanup.
            base = b"poll_seconds = 1\r\n"
            local_toml.write_bytes(base)
            with clice_common.scoped_clice_lint_config(ws, compdb_dir, []):
                current = local_toml.read_bytes()
                local_toml.write_bytes(b"# user note\r\n" + current)
            self.assertEqual(local_toml.read_bytes(), b"# user note\r\n" + base)

    def test_concurrent_scoped_configs_serialize_without_corruption(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            ws = Path(directory).resolve()
            compdb_dir = ws / "tmp_db"
            compdb_dir.mkdir()
            clice_dir = ws / ".clice"
            clice_dir.mkdir()
            local_toml = clice_dir / "clice.local.toml"
            original = b"poll_seconds = 3\r\n"
            local_toml.write_bytes(original)

            active = [0]
            max_active = [0]
            errors: list[BaseException] = []

            def worker(idx: int) -> None:
                try:
                    with clice_common.scoped_clice_lint_config(ws, compdb_dir, [f"mods/m{idx}.cppm"]) as tag:
                        active[0] += 1
                        max_active[0] = max(max_active[0], active[0])
                        data = local_toml.read_bytes()
                        parsed = tomllib.loads(data.decode("utf-8"))
                        self.assertEqual(parsed["poll_seconds"], 3)
                        self.assertIn(tag.encode("utf-8"), data)
                        time.sleep(0.08)
                        active[0] -= 1
                except BaseException as exc:  # pragma: no cover
                    errors.append(exc)

            threads = [threading.Thread(target=worker, args=(i,)) for i in range(3)]
            for t in threads:
                t.start()
            for t in threads:
                t.join(timeout=10)

            self.assertEqual(errors, [])
            self.assertEqual(max_active[0], 1, "scoped_clice_lint_config must serialize overlapping runs")
            self.assertEqual(local_toml.read_bytes(), original)

    def test_concurrent_subprocesses_serialize_file_lock(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            ws = Path(directory).resolve()
            compdb_dir = ws / "tmp_db"
            compdb_dir.mkdir()
            (ws / ".clice").mkdir()
            local_toml = ws / ".clice/clice.local.toml"
            original = b"poll_seconds = 7\r\n"
            local_toml.write_bytes(original)

            helper = (
                "import sys, time\n"
                "from pathlib import Path\n"
                f"sys.path.insert(0, {str(SCRIPTS_DIR)!r})\n"
                "import _clice_common as c\n"
                f"ws = Path({str(ws)!r})\n"
                f"db = Path({str(compdb_dir)!r})\n"
                "with c.scoped_clice_lint_config(ws, db, ['a.cppm']) as tag:\n"
                "    txt = (ws / '.clice/clice.local.toml').read_text(encoding='utf-8')\n"
                "    assert tag in txt\n"
                "    time.sleep(0.15)\n"
            )
            p1 = subprocess.Popen([sys.executable, "-c", helper])
            p2 = subprocess.Popen([sys.executable, "-c", helper])
            self.assertEqual(p1.wait(timeout=15), 0)
            self.assertEqual(p2.wait(timeout=15), 0)
            self.assertEqual(local_toml.read_bytes(), original)

    def test_missing_ordinary_invalid_cpp_alongside_compiled_cppm_fails(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            ws = Path(directory).resolve()
            (ws / "clice.toml").write_text('default_configuration = "release"\n', encoding="utf-8")
            mod_cppm = ws / "m.cppm"
            mod_cppm.write_text("export module m;\nexport int ok() { return 1; }\n", encoding="utf-8")
            invalid_cpp = ws / "invalid.cpp"
            invalid_cpp.write_text("#error invalid\n", encoding="utf-8")

            db_path = ws / "compile_commands.json"
            db = [
                {
                    "directory": ws.as_posix(),
                    "file": mod_cppm.as_posix(),
                    "arguments": ["clang++", "-x", "c++-module", "-std=c++23", "-c", mod_cppm.as_posix()],
                }
            ]
            db_path.write_text(json.dumps(db), encoding="utf-8")

            # 1) --backend auto: compiled m.cppm + uncompiled invalid.cpp MUST return non-zero!
            args_auto = argparse.Namespace(paths=[mod_cppm, invalid_cpp], fix=False, backend="auto", jobs=1, quiet=True)
            tidy_called_with: list[list[Path]] = []

            def fake_clang_tidy(args, repo_root, cpp_files, *, database_info=None):
                tidy_called_with.append(list(cpp_files))
                return 1

            with (
                patch.object(lint_mod, "compile_database", return_value=(db_path, db)),
                patch.object(lint_mod, "find_clice", return_value=Path("fake-clice")),
                patch.object(lint_mod, "run_scoped_clice_lint", return_value=0),
                patch.object(lint_mod, "run_clang_tidy", side_effect=fake_clang_tidy),
            ):
                rc_auto = lint_mod.lint_cpp(args_auto, ws, [mod_cppm, invalid_cpp])
            self.assertNotEqual(rc_auto, 0)
            self.assertEqual(tidy_called_with, [[invalid_cpp.resolve()]])

            # 2) --backend clice (scoped paths): missing invalid.cpp MUST return 1 and name it!
            args_clice = argparse.Namespace(
                paths=[mod_cppm, invalid_cpp], fix=False, backend="clice", jobs=1, quiet=True
            )
            stderr_buf = io.StringIO()
            with (
                patch.object(lint_mod, "compile_database", return_value=(db_path, db)),
                patch.object(lint_mod, "find_clice", return_value=Path("fake-clice")),
                patch.object(lint_mod.sys, "stderr", stderr_buf),
            ):
                rc_clice = lint_mod.lint_cpp(args_clice, ws, [mod_cppm, invalid_cpp])
            self.assertEqual(rc_clice, 1)
            self.assertIn("invalid.cpp", stderr_buf.getvalue())

            # 3) --backend clice covering whole project MUST ensure compile_database runs before lint_clice!
            order: list[str] = []
            args_whole = argparse.Namespace(paths=[ws], fix=False, backend="clice", jobs=1, quiet=True)
            with (
                patch.object(
                    lint_mod, "compile_database", side_effect=lambda r: order.append("compdb") or (db_path, db)
                ),
                patch.object(lint_mod, "find_clice", return_value=Path("fake-clice")),
                patch.object(lint_mod, "lint_clice", side_effect=lambda *a: order.append("lint_clice") or 0),
            ):
                rc_whole = lint_mod.lint_cpp(args_whole, ws, [mod_cppm])
            self.assertEqual(rc_whole, 0)
            self.assertEqual(order, ["compdb", "lint_clice"])

    def test_worktree_suppression_pattern_for_external_loia(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory).resolve()
            worktree_ws = base / "engrave-mcp/.worktrees/wt1"
            ext_loia = base / "loia/modules/loia.core.cppm"
            worktree_ws.mkdir(parents=True)
            ext_loia.parent.mkdir(parents=True)
            ext_loia.touch()

            pat = clice_common.clice_suppression_pattern(ext_loia, worktree_ws)
            self.assertEqual(pat, "../../../loia/modules/loia.core.cppm")
            self.assertEqual(engine_lint_mod._suppression_pattern(ext_loia, worktree_ws), pat)

    def test_live_clice_lint_with_crlf_local_toml(self) -> None:
        clice_bin = clice_common.find_clice("lint")
        if clice_bin is None:
            self.skipTest("clice binary not installed")
        step2_ws = REPO_ROOT / "notes/runs/step2_tooling/project_ws"
        compdb = step2_ws / "compdb_bbuild_live/compile_commands.json"
        if not compdb.is_file():
            self.skipTest("notes/runs/step2_tooling/project_ws not present")

        local_toml = step2_ws / ".clice/clice.local.toml"
        prev = local_toml.read_bytes() if local_toml.is_file() else None
        crlf_user = b"poll_seconds = 0\r\n"
        try:
            local_toml.parent.mkdir(parents=True, exist_ok=True)
            local_toml.write_bytes(crlf_user)
            db = json.loads(compdb.read_text(encoding="utf-8"))
            clean_cpp = (step2_ws / "src/consumer_clean.cpp").resolve()
            units, _, _ = lint_mod.selected_units(db, {clean_cpp})
            rc = lint_mod.run_scoped_clice_lint(clice_bin, step2_ws, db, units, jobs=2, quiet=True)
            self.assertEqual(rc, 0)
            self.assertEqual(local_toml.read_bytes(), crlf_user)
        finally:
            if prev is not None:
                local_toml.write_bytes(prev)
            else:
                local_toml.unlink(missing_ok=True)


if __name__ == "__main__":
    unittest.main()
