"""Regression tests for scripts/bbuild.py target mapping, BEP staging, and compdb generation."""

import importlib.util
import io
import json
import os
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from unittest.mock import MagicMock, patch

REPO_ROOT = Path(__file__).resolve().parents[1]
BBUILD_PATH = REPO_ROOT / "scripts/bbuild.py"
SPEC = importlib.util.spec_from_file_location("bbuild_under_test", BBUILD_PATH)
assert SPEC and SPEC.loader
bbuild = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(bbuild)

MCP_PATH = REPO_ROOT / "scripts/bazel_server_mcp.py"
MCP_SPEC = importlib.util.spec_from_file_location("bazel_server_mcp_under_test", MCP_PATH)
assert MCP_SPEC and MCP_SPEC.loader
bazel_server_mcp = importlib.util.module_from_spec(MCP_SPEC)
MCP_SPEC.loader.exec_module(bazel_server_mcp)


class BBuildTests(unittest.TestCase):
    def test_resolve_targets_maps_host_engine_and_registry_check(self):
        self.assertNotIn("live_export_test", bbuild.HOST_TARGETS)
        labels = bbuild.resolve_targets(["engrave_mcp", "registry_check", "semantic_dump", "//:staging_test"])
        self.assertEqual(
            labels,
            [
                "//:engrave-mcp",
                "//:registry_dump",
                "//:registry_test",
                "@engrave//:semantic_dump",
                "//:staging_test",
            ],
        )

    def test_expected_host_outputs_for_aliases_and_groups(self):
        suffix = ".exe" if os.name == "nt" else ""
        self.assertEqual(
            bbuild.expected_host_outputs(bbuild.resolve_targets(["registry_check", ":engrave-mcp"])),
            [name + suffix for name in ("engrave-mcp", "registry_dump", "registry_test")],
        )
        for group in ("host_binaries", "all_binaries"):
            names = bbuild.expected_host_outputs(bbuild.resolve_targets([group]))
            self.assertIn("staging_test" + suffix, names)
            self.assertEqual("publication_test" + suffix in names, sys.platform.startswith("linux"))

    def test_stage_bep_outputs_copies_default_group_executables_only(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            src_dir = root / "bazel-out/bin"
            src_dir.mkdir(parents=True)
            ext = ".exe" if os.name == "nt" else ""
            exe_file = src_dir / f"engrave-mcp{ext}"
            obj_file = src_dir / "main.o"
            exe_file.write_bytes(b"binary-payload")
            obj_file.write_bytes(b"object-payload")
            os.chmod(exe_file, 0o755)

            bep_events = [
                {
                    "id": {"namedSet": {"id": "0"}},
                    "namedSetOfFiles": {
                        "files": [
                            {"uri": exe_file.as_uri()},
                            {"uri": obj_file.as_uri()},
                        ]
                    },
                },
                {
                    "completed": {
                        "outputGroup": [
                            {"name": "default", "fileSets": [{"id": "0"}]},
                        ]
                    }
                },
            ]
            bep_path = root / "bep.json"
            bep_path.write_text("\n".join(json.dumps(ev) for ev in bep_events) + "\n", encoding="utf-8")

            out_dir = root / "build/release"
            rc = bbuild.stage_bep_outputs(bep_path, out_dir)
            self.assertEqual(rc, 0)
            self.assertTrue((out_dir / f"engrave-mcp{ext}").is_file())
            self.assertFalse((out_dir / "main.o").exists())
            self.assertEqual((out_dir / f"engrave-mcp{ext}").read_bytes(), b"binary-payload")

    def test_stage_bep_outputs_checks_content_and_missing_outputs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            exe = root / ("test.exe" if os.name == "nt" else "test")
            exe.write_bytes(b"real")
            exe.chmod(0o755)
            bep = root / "bep"
            out = root / "out"
            events = [
                {"id": {"namedSet": {"id": "0"}}, "namedSetOfFiles": {"files": [{"uri": exe.as_uri()}]}},
                {"completed": {"outputGroup": [{"name": "default", "fileSets": [{"id": "0"}]}]}},
            ]
            bep.write_text("\n".join(map(json.dumps, events)))
            bbuild.stage_bep_outputs(bep, out)
            dst = out / exe.name
            dst.write_bytes(b"fake")
            os.utime(dst, ns=(exe.stat().st_atime_ns, exe.stat().st_mtime_ns))
            dst.chmod(0o555)
            bbuild.stage_bep_outputs(bep, out)
            self.assertEqual(dst.read_bytes(), b"real")
            os.utime(dst, (1, 1))
            mtime = dst.stat().st_mtime_ns
            bbuild.stage_bep_outputs(bep, out)
            self.assertEqual(dst.stat().st_mtime_ns, mtime)

            with self.assertRaisesRegex(RuntimeError, "omitted requested binaries"):
                bbuild.stage_bep_outputs(bep, out, expected_binaries=["absent"])
            exe.unlink()
            with self.assertRaisesRegex(RuntimeError, "missing on disk"):
                bbuild.stage_bep_outputs(bep, out)
            bep.write_text(json.dumps(events[1]))
            with self.assertRaisesRegex(RuntimeError, "undefined file set"):
                bbuild.stage_bep_outputs(bep, out)
            bep.write_text("")
            with self.assertRaisesRegex(RuntimeError, "No binaries"):
                bbuild.stage_bep_outputs(bep, out)

    def test_check_host_only_does_not_query_the_engine(self):
        with (
            patch.object(bbuild, "find_bazel", return_value="bazel"),
            patch.object(bbuild.subprocess, "call", return_value=0) as run,
        ):
            self.assertEqual(bbuild.main(["module-deps", "--check", "--host-only"]), 0)
            cmd = run.call_args.args[0]
            self.assertEqual(run.call_count, 1)
            self.assertEqual(cmd[cmd.index("--package") + 1], "//")
            self.assertIn("--check", cmd)

    def test_refresh_deps_forces_uncached_regeneration_and_rejects_check(self):
        for flag in ("--refresh-deps", "--sync-deps"):
            with (
                self.subTest(flag=flag),
                patch.object(bbuild, "find_bazel", return_value="bazel"),
                patch.object(bbuild, "run_module_deps", return_value=0) as run_deps,
                patch.object(bbuild, "stage_bep_outputs", return_value=0),
                patch.object(bbuild.subprocess, "call", return_value=0),
            ):
                self.assertEqual(bbuild.main(["build", flag, "engrave_mcp"]), 0)
                run_deps.assert_called_once()
                self.assertFalse(run_deps.call_args.kwargs["check"])
                self.assertIsNone(run_deps.call_args.kwargs["cache_dir"])

        for bad in (
            ["build", "--refresh-deps", "--check", "engrave_mcp"],
            ["module-deps", "--sync-deps", "--check"],
            ["clean", "--refresh-deps"],
        ):
            with self.subTest(bad=bad), self.assertRaises(SystemExit):
                bbuild.main(bad)

    def test_stage_bep_outputs_includes_runtime_libraries_and_preserves_default_outputs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            out_dir = root / "build/asan"
            default_dir = root / "default"
            runtime_dir = root / "runtime"
            default_dir.mkdir()
            runtime_dir.mkdir()
            suffix = ".dll" if os.name == "nt" else ".so"
            runtime = runtime_dir / f"libsanitizer{suffix}"
            default = default_dir / f"libshared{suffix}"
            duplicate = runtime_dir / default.name
            for path, content in [(runtime, b"sanitizer"), (default, b"default"), (duplicate, b"duplicate")]:
                path.write_bytes(content)

            bep_events = [
                {
                    "id": {"namedSet": {"id": "0"}},
                    "namedSetOfFiles": {"files": [{"uri": default.as_uri()}]},
                },
                {
                    "id": {"namedSet": {"id": "1"}},
                    "namedSetOfFiles": {
                        "files": [{"uri": duplicate.as_uri()}, {"uri": runtime.as_uri()}, {"uri": runtime.as_uri()}]
                    },
                },
                {
                    "completed": {
                        "outputGroup": [
                            {"name": "default", "fileSets": [{"id": "0"}]},
                            {"name": "runtime_dynamic_libraries", "fileSets": [{"id": "1"}]},
                        ]
                    }
                },
            ]
            bep_path = root / "bep.json"
            bep_path.write_text("\n".join(json.dumps(event) for event in bep_events), encoding="utf-8")

            bbuild.stage_bep_outputs(bep_path, out_dir)

            self.assertEqual(
                {path.name: path.read_bytes() for path in out_dir.iterdir()},
                {default.name: b"default", runtime.name: b"sanitizer"},
            )

    def test_stage_bep_outputs_stages_pdb_file_on_windows(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            src_dir = root / "bazel-out/bin"
            src_dir.mkdir(parents=True)
            ext = ".exe" if os.name == "nt" else ""
            exe_file = src_dir / f"engrave-mcp{ext}"
            pdb_file = src_dir / "engrave-mcp.pdb"
            obj_file = src_dir / "main.obj"
            exe_file.write_bytes(b"binary-payload")
            pdb_file.write_bytes(b"pdb-payload")
            obj_file.write_bytes(b"obj-payload")
            os.chmod(exe_file, 0o755)

            bep_events = [
                {
                    "id": {"namedSet": {"id": "0"}},
                    "namedSetOfFiles": {"files": [{"uri": exe_file.as_uri()}, {"uri": obj_file.as_uri()}]},
                },
                {
                    "id": {"namedSet": {"id": "1"}},
                    "namedSetOfFiles": {"files": [{"uri": pdb_file.as_uri()}]},
                },
                {
                    "completed": {
                        "outputGroup": [
                            {"name": "default", "fileSets": [{"id": "0"}]},
                            {"name": "pdb_file", "fileSets": [{"id": "1"}]},
                        ]
                    }
                },
            ]
            bep_path = root / "bep.json"
            bep_path.write_text("\n".join(json.dumps(ev) for ev in bep_events) + "\n", encoding="utf-8")

            out_dir = root / "build/releasedbg"
            rc = bbuild.stage_bep_outputs(bep_path, out_dir)
            self.assertEqual(rc, 0)
            self.assertTrue((out_dir / f"engrave-mcp{ext}").is_file())
            self.assertFalse((out_dir / "main.obj").exists())
            if os.name == "nt":
                self.assertEqual((out_dir / "engrave-mcp.pdb").read_bytes(), b"pdb-payload")
            else:
                self.assertFalse((out_dir / "engrave-mcp.pdb").exists())

    def test_stage_bep_outputs_stages_sibling_pdb_on_windows(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            src_dir = root / "bazel-out/bin"
            src_dir.mkdir(parents=True)
            ext = ".exe" if os.name == "nt" else ""
            exe_file = src_dir / f"engrave-mcp{ext}"
            pdb_file = src_dir / "engrave-mcp.pdb"
            exe_file.write_bytes(b"binary-payload")
            pdb_file.write_bytes(b"sibling-pdb-payload")
            os.chmod(exe_file, 0o755)

            bep_events = [
                {
                    "id": {"namedSet": {"id": "0"}},
                    "namedSetOfFiles": {"files": [{"uri": exe_file.as_uri()}]},
                },
                {
                    "completed": {
                        "outputGroup": [
                            {"name": "default", "fileSets": [{"id": "0"}]},
                        ]
                    }
                },
            ]
            bep_path = root / "bep.json"
            bep_path.write_text("\n".join(json.dumps(ev) for ev in bep_events) + "\n", encoding="utf-8")

            out_dir = root / "build/releasedbg"
            rc = bbuild.stage_bep_outputs(bep_path, out_dir, stage_sibling_pdbs=True)
            self.assertEqual(rc, 0)
            self.assertTrue((out_dir / f"engrave-mcp{ext}").is_file())
            if os.name == "nt":
                self.assertEqual((out_dir / "engrave-mcp.pdb").read_bytes(), b"sibling-pdb-payload")
            else:
                self.assertFalse((out_dir / "engrave-mcp.pdb").exists())

    def test_releasedbg_and_debug_profiles_request_pdb_output_group(self):
        for profile, expect_pdb in (("releasedbg", True), ("debug", True), ("release", False)):
            captured: list[list[str]] = []

            def fake_call(cmd, **kwargs):
                captured.append(cmd)
                return 0

            with (
                patch.object(bbuild, "find_bazel", return_value="fake-bazel"),
                patch.object(bbuild.subprocess, "call", side_effect=fake_call),
                patch.object(bbuild, "stage_bep_outputs", return_value=0),
            ):
                rc = bbuild.main(["--profile", profile, "build", "engrave_mcp"])

            self.assertEqual(rc, 0)
            bazel_cmds = [cmd for cmd in captured if cmd and cmd[0] == "fake-bazel"]
            self.assertEqual(len(bazel_cmds), 1)
            cmd = bazel_cmds[0]
            self.assertIn(f"--config={profile}", cmd)
            expected_groups = (
                "+runtime_dynamic_libraries,+pdb_file"
                if os.name == "nt" and expect_pdb
                else "+runtime_dynamic_libraries"
            )
            self.assertIn(f"--output_groups={expected_groups}", cmd)
            self.assertIn("--nobuild_event_json_file_path_conversion", cmd)

        for rc_path in (
            REPO_ROOT / "bazel/engrave_mcp.bazelrc",
            REPO_ROOT / "vendor/engrave/bazel/engrave.bazelrc",
        ):
            lines = rc_path.read_text(encoding="utf-8").splitlines()
            releasedbg_lines = [line for line in lines if line.startswith("build:releasedbg ")]
            self.assertEqual(len(releasedbg_lines), 1)
            self.assertIn("--features=generate_pdb_file", releasedbg_lines[0])

    def test_generate_compdb_expands_cfg_strips_pch_and_deduplicates_pic(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            execroot = root / "execroot"
            (root / "engrave_mcp").mkdir(parents=True)
            src = root / "engrave_mcp/main.cpp"
            src.write_text("int main() { return 0; }\n", encoding="utf-8")

            # Simulate execroot relative paths and xclang config file (including nested @sdk.cfg).
            (execroot / "engrave_mcp").mkdir(parents=True)
            (execroot / "engrave_mcp/main.cpp").write_text("int main() { return 0; }\n", encoding="utf-8")
            cfg_dir = execroot / "external/xclang/bin"
            sdk_dir = execroot / "external/xclang_sdk"
            sysroot_dir = execroot / "external/xclang/sysroot"
            inc_dir = execroot / "external/xclang/include/c++/v1"
            msvc_inc_dir = sdk_dir / "VC/include"
            cfg_dir.mkdir(parents=True)
            sysroot_dir.mkdir(parents=True)
            inc_dir.mkdir(parents=True)
            msvc_inc_dir.mkdir(parents=True)
            sdk_cfg = sdk_dir / "sdk.cfg"
            sdk_cfg.write_text(
                "-Xmicrosoft-windows-sys-root external/xclang_sdk\n-imsvc external/xclang_sdk/VC/include\n",
                encoding="utf-8",
            )
            cfg_file = cfg_dir / "x86_64.cfg"
            cfg_file.write_text(
                "@../../xclang_sdk/sdk.cfg\n"
                "--target=x86_64-unknown-linux-gnu\n"
                "--sysroot=external/xclang/sysroot\n"
                "-stdlib++-isystem external/xclang/include/c++/v1\n"
                "-rtlib=compiler-rt\n"
                "-stdlib=libc++\n"
                "-fuse-ld=lld\n"
                "-L external/xclang/lib\n",
                encoding="utf-8",
            )

            aquery_payload = {
                "actions": [
                    {
                        "arguments": [
                            "clang++",
                            "--config=external/xclang/bin/x86_64.cfg",
                            "-std=c++23",
                            "-Xclang",
                            "-fno-validate-pch",
                            "-Xclang",
                            "-isysroot",
                            "-Xclang",
                            ".",
                            "-fPIC",
                            "-include-pch",
                            "bazel-out/engraving.pch",
                            "-c",
                            str(src),
                            "-o",
                            "bazel-out/main.pic.o",
                        ]
                    },
                    {
                        "arguments": [
                            "clang++",
                            "--config=external/xclang/bin/x86_64.cfg",
                            "-std=c++23",
                            "-include-pch",
                            "bazel-out/engraving.pch",
                            "-c",
                            str(src),
                            "-o",
                            "bazel-out/main.o",
                        ]
                    },
                ]
            }

            def fake_run(cmd, **kwargs):
                res = MagicMock()
                res.returncode = 0
                res.stderr = ""
                if cmd[1] == "info":
                    res.stdout = str(execroot) + "\n"
                else:
                    res.stdout = json.dumps(aquery_payload)
                return res

            out_dir = root / "build/release"
            with (
                patch.object(bbuild.subprocess, "call", return_value=0),
                patch.object(bbuild.subprocess, "run", side_effect=fake_run),
            ):
                rc = bbuild.generate_compdb("bazel", root, {}, [], [], ["//:all_binaries"], out_dir)

            self.assertEqual(rc, 0)
            entries = json.loads((out_dir / "compile_commands.json").read_text(encoding="utf-8"))
            self.assertEqual(len(entries), 1)
            args = entries[0]["arguments"]
            self.assertNotIn("-include-pch", args)
            self.assertNotIn("-fno-validate-pch", args)
            self.assertNotIn("-isysroot", args)
            self.assertFalse(any(a.startswith("--config=") for a in args))
            self.assertFalse(any(a.startswith("@") for a in args))
            self.assertFalse(any(a.startswith(("-rtlib=", "-stdlib=", "-fuse-ld=", "-L")) for a in args))
            self.assertNotIn("-L", args)
            self.assertIn("--target=x86_64-unknown-linux-gnu", args)
            self.assertIn(f"--sysroot={str(sysroot_dir.resolve()).replace(chr(92), '/')}", args)
            self.assertIn("-Xmicrosoft-windows-sys-root", args)
            self.assertIn(str(sdk_dir.resolve()).replace("\\", "/"), args)
            self.assertIn("-imsvc", args)
            self.assertIn(str(msvc_inc_dir.resolve()).replace("\\", "/"), args)

    def test_generate_compdb_handles_cppm_single_pass_two_phase_and_external_modules(self):
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory).resolve()
            root = base / "engrave_mcp_repo"
            output_base = base / "output_base"
            execroot = output_base / "execroot/_main"
            sibling_loia = base / "loia"
            (root / "engrave_mcp").mkdir(parents=True)
            (execroot / "engrave_mcp").mkdir(parents=True)
            (output_base / "external/loia+/modules").mkdir(parents=True)
            (output_base / "external/zlib+/src").mkdir(parents=True)
            (sibling_loia / "modules").mkdir(parents=True)

            local_cppm = root / "engrave_mcp/host.cppm"
            local_cppm.write_text("export module engrave.host;\n", encoding="utf-8")
            (execroot / "engrave_mcp/host.cppm").write_text("export module engrave.host;\n", encoding="utf-8")

            local_cpp = root / "engrave_mcp/app.cpp"
            local_cpp.write_text("import engrave.host;\n", encoding="utf-8")
            (execroot / "engrave_mcp/app.cpp").write_text("import engrave.host;\n", encoding="utf-8")

            ext_loia_cppm = output_base / "external/loia+/modules/loia.core.cppm"
            ext_loia_cppm.write_text("export module loia.core;\n", encoding="utf-8")

            sib_loia_cppm = sibling_loia / "modules/loia.json.ixx"
            sib_loia_cppm.write_text("export module loia.json;\n", encoding="utf-8")

            ext_zlib_c = output_base / "external/zlib+/src/adler32.c"
            ext_zlib_c.write_text("int adler32() { return 0; }\n", encoding="utf-8")

            full_pcm = execroot / "bazel-out/loia.core.full.pcm"
            full_pcm.parent.mkdir(parents=True, exist_ok=True)
            full_pcm.write_bytes(b"pcm")

            captured_queries: list[str] = []
            aquery_payload = {
                "actions": [
                    # Single-pass local .cppm with ephemeral module flags
                    {
                        "mnemonic": "CppCompile",
                        "arguments": [
                            "clang++",
                            "-x",
                            "c++-module",
                            "-std=c++23",
                            "-fmodules-reduced-bmi",
                            "-fmodule-output=bazel-out/host.pcm",
                            "-fmodule-file=loia.core=bazel-out/loia.core.pcm",
                            "-fprebuilt-module-path=bazel-out/pcms",
                            "-Xclang",
                            "-fmodules-embed-all-files",
                            "-Xclang",
                            "-fmodule-file-home-is-cwd",
                            "@bazel-out/_modmaps/host/host.modmap.rsp",
                            "-c",
                            str(local_cppm),
                            "-o",
                            "bazel-out/host.o",
                        ],
                    },
                    # Two-phase external @loia .cppm precompile (positional source, no -c)
                    {
                        "mnemonic": "CppModulePrecompile",
                        "arguments": [
                            "clang++",
                            "-x",
                            "c++-module",
                            "--precompile",
                            "-std=c++23",
                            "-fmodules-reduced-bmi",
                            "-fmodule-output",
                            "bazel-out/loia.core.pcm",
                            "-o",
                            "bazel-out/loia.core.full.pcm",
                            "external/loia+/modules/loia.core.cppm",
                        ],
                    },
                    # Two-phase codegen action (.full.pcm -> .o): must be skipped
                    {
                        "mnemonic": "CppModuleCodegen",
                        "arguments": [
                            "clang++",
                            "-c",
                            "bazel-out/loia.core.full.pcm",
                            "-o",
                            "bazel-out/loia.core.o",
                        ],
                    },
                    # Sibling external .ixx module interface (e.g., local_path_override ../loia)
                    {
                        "mnemonic": "CppCompile",
                        "arguments": [
                            "clang++",
                            "-x",
                            "c++-module",
                            "-std=c++23",
                            "-fno-modules-reduced-bmi",
                            "-fmodule-file",
                            "loia.core=bazel-out/loia.core.pcm",
                            "-c",
                            str(sib_loia_cppm),
                            "-o",
                            "bazel-out/loia.json.o",
                        ],
                    },
                    # External third-party .c: must remain excluded
                    {
                        "mnemonic": "CppCompile",
                        "arguments": [
                            "clang",
                            "-c",
                            "external/zlib+/src/adler32.c",
                            "-o",
                            "bazel-out/adler32.o",
                        ],
                    },
                    # Consumer .cpp with stock Bazel @...modmap and @...modmap.rsp
                    {
                        "mnemonic": "CppCompile",
                        "arguments": [
                            "clang++",
                            "-std=c++23",
                            "@bazel-out/app.modmap",
                            "@bazel-out/_modmaps/app/app.modmap.rsp",
                            "-c",
                            str(local_cpp),
                            "-o",
                            "bazel-out/app.o",
                        ],
                    },
                ]
            }

            def fake_run(cmd, **kwargs):
                res = MagicMock()
                res.returncode = 0
                res.stderr = ""
                if cmd[1] == "info":
                    res.stdout = str(execroot) + "\n"
                else:
                    captured_queries.append(cmd[-1])
                    res.stdout = json.dumps(aquery_payload)
                return res

            out_dir = root / "build/release"
            with (
                patch.object(bbuild.subprocess, "call", return_value=0),
                patch.object(bbuild.subprocess, "run", side_effect=fake_run),
            ):
                rc = bbuild.generate_compdb("bazel", root, {}, [], [], ["//:engrave-mcp"], out_dir)

            self.assertEqual(rc, 0)
            self.assertEqual(captured_queries, ['mnemonic("CppCompile|CppModulePrecompile", deps(//:engrave-mcp))'])
            entries = json.loads((out_dir / "compile_commands.json").read_text(encoding="utf-8"))
            by_file = {Path(e["file"]).resolve(): e["arguments"] for e in entries}

            # Local .cppm, local .cpp, external @loia .cppm, and sibling .ixx are included;
            # CppModuleCodegen (.pcm) and external third-party .c are excluded.
            self.assertEqual(
                set(by_file),
                {local_cppm.resolve(), local_cpp.resolve(), ext_loia_cppm.resolve(), sib_loia_cppm.resolve()},
            )

            # Verify ephemeral module flags are stripped and -x c++-module is preserved.
            for src_path in (local_cppm, ext_loia_cppm, sib_loia_cppm):
                args = by_file[src_path.resolve()]
                self.assertIn("-x", args)
                self.assertIn("c++-module", args)
                self.assertNotIn("--precompile", args)
                self.assertNotIn("-fmodules-reduced-bmi", args)
                self.assertNotIn("-fno-modules-reduced-bmi", args)
                self.assertNotIn("-fmodules-embed-all-files", args)
                self.assertNotIn("-fmodule-file-home-is-cwd", args)
                self.assertFalse(any(a.startswith("-fmodule-output") for a in args))
                self.assertFalse(any(a.startswith("-fmodule-file") for a in args))
                self.assertFalse(any(a.startswith("-fprebuilt-module-path") for a in args))
                self.assertFalse(any(a.startswith("@") for a in args))
                self.assertFalse(any(a.lower().endswith(".pcm") for a in args))
                self.assertIn("-c", args)
                c_idx = args.index("-c")
                self.assertEqual(args[c_idx + 1], str(src_path.resolve()).replace("\\", "/"))

            app_args = by_file[local_cpp.resolve()]
            self.assertFalse(any(a.startswith("@") for a in app_args))
            self.assertIn("-c", app_args)

    def test_generate_compdb_strips_depfile_flags(self):
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory).resolve()
            root = base / "repo"
            output_base = base / "output_base"
            execroot = output_base / "execroot/_main"
            (root / "engrave_mcp").mkdir(parents=True)
            (execroot / "engrave_mcp").mkdir(parents=True)
            clang_bin = output_base / "external/xclang/bin/clang.exe"
            clang_bin.parent.mkdir(parents=True)
            clang_bin.write_text("", encoding="utf-8")

            local_cppm = root / "engrave_mcp/mod.cppm"
            local_cppm.write_text("export module foo;\n", encoding="utf-8")
            (execroot / "engrave_mcp/mod.cppm").write_text("export module foo;\n", encoding="utf-8")
            local_cpp = root / "engrave_mcp/app.cpp"
            local_cpp.write_text("import foo;\n", encoding="utf-8")
            (execroot / "engrave_mcp/app.cpp").write_text("import foo;\n", encoding="utf-8")

            aquery_payload = {
                "actions": [
                    {
                        "mnemonic": "CppModulePrecompile",
                        "arguments": [
                            "external/xclang/bin/clang.exe",
                            "-std=c++23",
                            "-x",
                            "c++-module",
                            "--precompile",
                            "-fmodules-reduced-bmi",
                            "-fmodule-output=bazel-out/x64_windows-opt/bin/foo.pcm",
                            "@bazel-out/x64_windows-opt/bin/foo.modmap.rsp",
                            str(local_cppm),
                            "-o",
                            "bazel-out/x64_windows-opt/bin/foo.full.pcm",
                            "-MD",
                            "-MF",
                            "bazel-out/x64_windows-opt/bin/foo.full.pcm.unused.d",
                            "-fmodule-file-deps",
                        ],
                    },
                    {
                        "mnemonic": "CppCompile",
                        "arguments": [
                            "external/xclang/bin/clang.exe",
                            "-std=c++23",
                            "@bazel-out/k8-opt/bin/app.modmap.rsp",
                            "-c",
                            str(local_cpp),
                            "-o",
                            "bazel-out/k8-opt/bin/engrave_mcp/app.o",
                            "-MD",
                            "-MF",
                            "bazel-out/k8-opt/bin/engrave_mcp/app.o.unused.d",
                            "-fmodule-file-deps",
                        ],
                    },
                ]
            }

            def fake_run(cmd, **kwargs):
                if "info" in cmd:
                    return bbuild.subprocess.CompletedProcess(cmd, 0, stdout=f"{execroot}\n", stderr="")
                return bbuild.subprocess.CompletedProcess(cmd, 0, stdout=json.dumps(aquery_payload), stderr="")

            out_dir = root / "build/release"
            with (
                patch.object(bbuild.subprocess, "call", return_value=0),
                patch.object(bbuild.subprocess, "run", side_effect=fake_run),
            ):
                rc = bbuild.generate_compdb("bazel", root, {}, [], [], ["//:engrave-mcp"], out_dir)

            self.assertEqual(rc, 0)
            entries = json.loads((out_dir / "compile_commands.json").read_text(encoding="utf-8"))
            by_file = {Path(e["file"]).resolve(): e["arguments"] for e in entries}
            self.assertEqual(set(by_file), {local_cppm.resolve(), local_cpp.resolve()})
            for src_path in (local_cppm, local_cpp):
                args = by_file[src_path.resolve()]
                self.assertEqual(args[0], str(clang_bin).replace("\\", "/"))
                self.assertNotIn("-MD", args)
                self.assertNotIn("-MF", args)
                self.assertNotIn("-fmodule-file-deps", args)
                self.assertFalse(any(a.startswith("@") for a in args))

    def test_stage_bep_outputs_skips_pcm_on_linux(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            src_dir = root / "bazel-out/bin"
            src_dir.mkdir(parents=True)
            exe_file = src_dir / "engrave-mcp"
            pcm_file = src_dir / "loia.core.pcm"
            exe_file.write_bytes(b"elf-binary")
            pcm_file.write_bytes(b"bmi-payload")
            os.chmod(exe_file, 0o755)
            os.chmod(pcm_file, 0o755)

            bep_events = [
                {
                    "id": {"namedSet": {"id": "0"}},
                    "namedSetOfFiles": {"files": [{"uri": exe_file.as_uri()}, {"uri": pcm_file.as_uri()}]},
                },
                {"completed": {"outputGroup": [{"name": "default", "fileSets": [{"id": "0"}]}]}},
            ]
            bep_path = root / "bep.json"
            bep_path.write_text("\n".join(json.dumps(ev) for ev in bep_events) + "\n", encoding="utf-8")

            out_dir = root / "build/release"
            uri_map = {exe_file.as_uri(): exe_file, pcm_file.as_uri(): pcm_file}
            with (
                patch.object(bbuild, "_uri_to_path", side_effect=uri_map.get),
                patch.object(bbuild.os, "name", "posix"),
                patch.object(bbuild.os, "access", return_value=True),
            ):
                rc = bbuild.stage_bep_outputs(bep_path, out_dir)
            self.assertEqual(rc, 0)
            self.assertTrue((out_dir / "engrave-mcp").is_file())
            self.assertFalse((out_dir / "loia.core.pcm").exists())

    def test_generate_compdb_strips_linux_static_libs_c_stdlib_and_rebases_include(self):
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory).resolve()
            root = base / "repo"
            output_base = base / "output_base"
            execroot = output_base / "execroot/_main"
            (root / "engrave_mcp").mkdir(parents=True)
            (execroot / "engrave_mcp").mkdir(parents=True)
            (output_base / "external/loia+").mkdir(parents=True)
            cfg_dir = output_base / "external/xclang/cfg"
            cfg_dir.mkdir(parents=True)
            cxx_inc = output_base / "external/xclang/include/c++/v1"
            cxx_inc.mkdir(parents=True)

            linux_cfg = cfg_dir / "x86_64-linux-gnu.cfg"
            linux_cfg.write_text(
                "--target=x86_64-unknown-linux-gnu\n"
                "-stdlib++-isystem external/xclang/include/c++/v1\n"
                "-static-libstdc++\n"
                "-static-libgcc\n",
                encoding="utf-8",
            )
            extra_inc = output_base / "external/loia+/extra.inc"
            extra_inc.write_text("#define EXTRA 1\n", encoding="utf-8")

            c_src = root / "engrave_mcp/shim.c"
            c_src.write_text("int shim(void) { return 0; }\n", encoding="utf-8")
            cpp_src = root / "engrave_mcp/unit.cpp"
            cpp_src.write_text("int unit() { return 1; }\n", encoding="utf-8")

            aquery_payload = {
                "actions": [
                    {
                        "mnemonic": "CppCompile",
                        "arguments": [
                            "clang",
                            "--config=external/xclang/cfg/x86_64-linux-gnu.cfg",
                            "-stdlib++-isystem",
                            "external/xclang/include/c++/v1",
                            "-include",
                            "external/loia+/extra.inc",
                            "-include",
                            "plain_search_header.h",
                            "-c",
                            str(c_src),
                            "-o",
                            "bazel-out/shim.o",
                        ],
                    },
                    {
                        "mnemonic": "CppCompile",
                        "arguments": [
                            "clang++",
                            "--config=external/xclang/cfg/x86_64-linux-gnu.cfg",
                            "-includeexternal/loia+/extra.inc",
                            "-includeplain_attached.h",
                            "-c",
                            str(cpp_src),
                            "-o",
                            "bazel-out/unit.o",
                        ],
                    },
                ]
            }

            def fake_run(cmd, **kwargs):
                res = MagicMock()
                res.returncode = 0
                res.stderr = ""
                res.stdout = str(execroot) + "\n" if cmd[1] == "info" else json.dumps(aquery_payload)
                return res

            out_dir = root / "build/release"
            with (
                patch.object(bbuild.subprocess, "call", return_value=0),
                patch.object(bbuild.subprocess, "run", side_effect=fake_run),
            ):
                rc = bbuild.generate_compdb("bazel", root, {}, [], [], ["//:engrave-mcp"], out_dir)

            self.assertEqual(rc, 0)
            entries = json.loads((out_dir / "compile_commands.json").read_text(encoding="utf-8"))
            by_file = {Path(e["file"]).resolve(): e["arguments"] for e in entries}
            extra_posix = str(extra_inc.resolve()).replace("\\", "/")

            c_args = by_file[c_src.resolve()]
            self.assertNotIn("-static-libstdc++", c_args)
            self.assertNotIn("-static-libgcc", c_args)
            self.assertNotIn("-stdlib++-isystem", c_args)
            self.assertNotIn(str(cxx_inc.resolve()).replace("\\", "/"), c_args)
            inc_indices = [idx for idx, tok in enumerate(c_args) if tok == "-include"]
            self.assertEqual([c_args[idx + 1] for idx in inc_indices], [extra_posix, "plain_search_header.h"])

            cpp_args = by_file[cpp_src.resolve()]
            self.assertNotIn("-static-libstdc++", cpp_args)
            self.assertNotIn("-static-libgcc", cpp_args)
            self.assertIn("-stdlib++-isystem", cpp_args)
            self.assertIn(f"-include{extra_posix}", cpp_args)
            self.assertIn("-includeplain_attached.h", cpp_args)

    def test_dist_profile_passes_thinlto_cache_repo_env(self):
        self.assertIn("dist", bbuild.PROFILES)
        captured: list[list[str]] = []

        def fake_call(cmd, **kwargs):
            captured.append(cmd)
            return 0

        with (
            patch.object(bbuild, "find_bazel", return_value="fake-bazel"),
            patch.object(bbuild.subprocess, "call", side_effect=fake_call),
        ):
            rc = bbuild.main(["--profile", "dist", "fetch", "engrave_mcp"])

        self.assertEqual(rc, 0)
        self.assertEqual(len(captured), 1)
        cmd = captured[0]
        self.assertIn("--config=dist", cmd)
        expected_cache = str((REPO_ROOT / "build/.bazel_thinlto_cache").resolve())
        self.assertIn(f"--repo_env=XCLANG_THINLTO_CACHE={expected_cache}", cmd)
        if os.name != "nt":
            self.assertIn(f"--sandbox_writable_path={expected_cache}", cmd)

    def test_prune_disk_cache_evicts_oldest_and_cleans_tmp(self):
        with tempfile.TemporaryDirectory() as directory:
            cache = Path(directory)
            (cache / "ac/00").mkdir(parents=True)
            (cache / "cas/aa").mkdir(parents=True)
            (cache / "tmp/partial").mkdir(parents=True)

            (cache / "tmp/orphan").write_bytes(b"x" * 100)
            (cache / "tmp/partial/blob").write_bytes(b"y" * 100)

            old_ac = cache / "ac/00/old"
            old_cas = cache / "cas/aa/old"
            new_ac = cache / "ac/00/new"
            new_cas = cache / "cas/aa/new"

            old_ac.write_bytes(b"a" * 300)
            old_cas.write_bytes(b"b" * 400)
            new_ac.write_bytes(b"c" * 200)
            new_cas.write_bytes(b"d" * 300)

            os.utime(old_ac, ns=(1_000_000_000, 1_000_000_000))
            os.utime(old_cas, ns=(2_000_000_000, 2_000_000_000))
            os.utime(new_ac, ns=(3_000_000_000, 3_000_000_000))
            os.utime(new_cas, ns=(4_000_000_000, 4_000_000_000))

            before, after, removed = bbuild.prune_disk_cache(cache, max_bytes=500)

            self.assertEqual((before, after, removed), (1200, 500, 4))
            self.assertFalse(old_ac.exists())
            self.assertFalse(old_cas.exists())
            self.assertTrue(new_ac.is_file())
            self.assertTrue(new_cas.is_file())
            self.assertEqual(list((cache / "tmp").iterdir()), [])

    def test_prune_disk_cache_noop_when_within_budget_still_cleans_tmp(self):
        with tempfile.TemporaryDirectory() as directory:
            cache = Path(directory)
            (cache / "cas/01").mkdir(parents=True)
            (cache / "tmp").mkdir(parents=True)
            blob = cache / "cas/01/blob"
            blob.write_bytes(b"z" * 256)
            (cache / "tmp/stale").write_bytes(b"t" * 64)

            before, after, removed = bbuild.prune_disk_cache(cache, max_bytes=512)

            self.assertEqual((before, after, removed), (256, 256, 1))
            self.assertTrue(blob.is_file())
            self.assertEqual(list((cache / "tmp").iterdir()), [])

    def test_prune_cache_cli_runs_shutdown_before_prune_and_rejects_bad_limit(self):
        order: list[str] = []

        def fake_call(cmd, **kwargs):
            self.assertEqual(cmd, ["fake-bazel", "shutdown"])
            order.append("shutdown")
            return 0

        def fake_prune(path, max_bytes):
            self.assertEqual(path, REPO_ROOT / "build/.bazel_disk_cache")
            self.assertEqual(max_bytes, 3 * bbuild.MIB)
            order.append("prune")
            return (0, 0, 0)

        env_without_cache = {
            k: v for k, v in os.environ.items() if k not in {"ENGRAVE_BAZEL_DISK_CACHE", "ENGRAVE_BAZEL_REPO_CACHE"}
        }
        with (
            patch.dict(os.environ, env_without_cache, clear=True),
            patch.object(bbuild, "find_bazel", return_value="fake-bazel"),
            patch.object(bbuild.subprocess, "call", side_effect=fake_call),
            patch.object(bbuild, "prune_disk_cache", side_effect=fake_prune),
        ):
            rc = bbuild.main(["--max-disk-cache-mb", "3", "--shutdown", "prune-cache"])
        self.assertEqual(rc, 0)
        self.assertEqual(order, ["shutdown", "prune"])

        for bad_args in (["prune-cache"], ["--max-disk-cache-mb", "0", "prune-cache"]):
            with self.assertRaises(SystemExit) as ctx:
                bbuild.main(bad_args)
            self.assertNotEqual(ctx.exception.code, 0)

    def test_find_bazel_prefers_pixi_bazelisk_over_path(self):
        with tempfile.TemporaryDirectory() as directory:
            pixi_prefix = Path(directory) / ".pixi/envs/default"
            pixi_bazelisk = pixi_prefix / "bin/bazelisk"
            pixi_bazelisk.parent.mkdir(parents=True)
            pixi_bazelisk.write_text("", encoding="utf-8")

            with patch("shutil.which", return_value="/usr/local/bin/bazel"):
                self.assertEqual(bbuild.find_bazel(pixi_prefix), str(pixi_bazelisk))

            pixi_bazelisk.unlink()
            with patch(
                "shutil.which", side_effect=lambda name: "/usr/bin/bazelisk" if name == "bazelisk" else "/usr/bin/bazel"
            ):
                self.assertEqual(bbuild.find_bazel(pixi_prefix), "/usr/bin/bazelisk")

    def test_prune_disk_cache_rejects_symlink_root(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            target = root / "real_cache"
            (target / "cas/00").mkdir(parents=True)
            victim = target / "cas/00/blob"
            victim.write_bytes(b"a" * 200)
            link = root / "link_cache"
            try:
                link.symlink_to(target, target_is_directory=True)
            except OSError as error:
                self.skipTest(f"symlink creation unavailable: {error}")

            with self.assertRaises(ValueError):
                bbuild.prune_disk_cache(link, max_bytes=1)
            self.assertTrue(victim.is_file())

    def test_cache_dir_env_overrides(self):
        with tempfile.TemporaryDirectory() as directory:
            custom_repo = Path(directory) / "shared-repo-cache"
            custom_disk = Path(directory) / "shared-disk-cache"
            seen: list[list[str]] = []

            def fake_call(cmd, **kwargs):
                seen.append(cmd)
                return 0

            with (
                patch.dict(
                    os.environ,
                    {
                        "ENGRAVE_BAZEL_REPO_CACHE": str(custom_repo),
                        "ENGRAVE_BAZEL_DISK_CACHE": str(custom_disk),
                    },
                    clear=False,
                ),
                patch.object(bbuild, "find_bazel", return_value="fake-bazel"),
                patch.object(bbuild.subprocess, "call", side_effect=fake_call),
            ):
                rc = bbuild.main(["--profile", "release", "fetch", "engrave_mcp"])

            self.assertEqual(rc, 0)
            self.assertEqual(len(seen), 1)
            self.assertIn(f"--repository_cache={custom_repo.resolve()}", seen[0])
            self.assertIn(f"--disk_cache={custom_disk.resolve()}", seen[0])

    def test_profile_output_base_startup_flags(self):
        cmds: dict[str, list[str]] = {}
        for profile in ("release", "asan", "tsan"):
            captured: list[list[str]] = []

            def fake_call(cmd, **kwargs):
                captured.append(cmd)
                return 0

            with (
                patch.object(bbuild, "find_bazel", return_value="fake-bazel"),
                patch.object(bbuild.subprocess, "call", side_effect=fake_call),
                patch.object(bbuild, "stage_bep_outputs", return_value=0),
            ):
                rc = bbuild.main(["--profile", profile, "build", "engrave_mcp"])

            self.assertEqual(rc, 0)
            bazel_cmds = [cmd for cmd in captured if cmd and cmd[0] == "fake-bazel"]
            self.assertEqual(len(bazel_cmds), 1)
            cmds[profile] = bazel_cmds[0]

        self.assertEqual(cmds["release"][1], "build")
        self.assertFalse(any(arg.startswith("--output_base=") for arg in cmds["release"]))

        for profile in ("asan", "tsan"):
            self.assertTrue(cmds[profile][1].startswith("--output_base="), cmds[profile])
            self.assertEqual(cmds[profile][2], "build")
            self.assertTrue(cmds[profile][1].endswith(f"-{profile}"), cmds[profile])
        self.assertNotEqual(cmds["asan"][1], cmds["tsan"][1])

        shutdown_cmds: list[list[str]] = []
        with (
            patch.object(bbuild, "find_bazel", return_value="fake-bazel"),
            patch.object(bbuild.subprocess, "call", side_effect=lambda cmd, **kw: shutdown_cmds.append(cmd) or 0),
            patch.object(bbuild, "prune_disk_cache", return_value=(0, 0, 0)),
        ):
            rc = bbuild.main(["--profile", "asan", "--max-disk-cache-mb", "3", "--shutdown", "prune-cache"])
        self.assertEqual(rc, 0)
        self.assertEqual(shutdown_cmds, [["fake-bazel", cmds["asan"][1], "shutdown"]])

    def test_profile_output_base_resolution_precedence(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            fake_home = tmp / "home"
            fake_home.mkdir()
            rc_root = tmp / "rc-root"
            env_root = tmp / "env-root"
            (fake_home / ".bazelrc").write_text(
                f"# comment\nstartup --output_user_root={rc_root}\n",
                encoding="utf-8",
            )

            self.assertIsNone(bbuild.profile_output_base(REPO_ROOT, "release"))

            with (
                patch.dict(os.environ, {"ENGRAVE_BAZEL_OUTPUT_BASE_ROOT": str(env_root)}, clear=False),
                patch.object(Path, "home", return_value=fake_home),
            ):
                env_base = bbuild.profile_output_base(REPO_ROOT, "asan")
            assert env_base is not None
            self.assertEqual(env_base.parent, env_root.resolve())
            self.assertTrue(env_base.name.endswith("-asan"))

            env_without = {k: v for k, v in os.environ.items() if k != "ENGRAVE_BAZEL_OUTPUT_BASE_ROOT"}
            with (
                patch.dict(os.environ, env_without, clear=True),
                patch.object(Path, "home", return_value=fake_home),
            ):
                rc_base = bbuild.profile_output_base(REPO_ROOT, "tsan")
            assert rc_base is not None
            self.assertEqual(rc_base.parent, rc_root.resolve())
            self.assertTrue(rc_base.name.endswith("-tsan"))

    def test_preload_matches_build_flags_with_nobuild_and_skips_checks_and_staging(self):
        cases = [
            (["--profile", "release"], []),
            (["--profile", "releasedbg", "--playback-harness", "-j", "4"], ["engrave_mcp"]),
        ]
        for flags, targets in cases:
            preload_calls: list[list[str]] = []
            build_calls: list[list[str]] = []

            with (
                patch.object(bbuild, "find_bazel", return_value="fake-bazel"),
                patch.object(bbuild.subprocess, "call", side_effect=lambda cmd, **kw: preload_calls.append(cmd) or 0),
                patch.object(bbuild, "stage_bep_outputs", side_effect=AssertionError("preload must not stage outputs")),
            ):
                rc_preload = bbuild.main([*flags, "preload", *targets])

            with (
                patch.object(bbuild, "find_bazel", return_value="fake-bazel"),
                patch.object(bbuild.subprocess, "call", side_effect=lambda cmd, **kw: build_calls.append(cmd) or 0),
                patch.object(bbuild, "stage_bep_outputs", return_value=0),
            ):
                rc_build = bbuild.main([*flags, "build", *targets])

            self.assertEqual(rc_preload, 0)
            self.assertEqual(rc_build, 0)
            # preload skips check_native_includes.py and invokes Bazel directly once.
            self.assertEqual(len(preload_calls), 1)
            preload_cmd = preload_calls[0]
            self.assertEqual(preload_cmd[0], "fake-bazel")
            self.assertIn("--nobuild", preload_cmd)
            self.assertFalse(any("check_native_includes.py" in arg for arg in preload_cmd))
            self.assertFalse(any(arg.startswith("--build_event_json_file=") for arg in preload_cmd))
            self.assertNotIn("--nobuild_event_json_file_path_conversion", preload_cmd)

            bazel_build_cmds = [cmd for cmd in build_calls if cmd and cmd[0] == "fake-bazel"]
            self.assertEqual(len(bazel_build_cmds), 1)
            normalized_preload = [arg for arg in preload_cmd if arg != "--nobuild"]
            normalized_build = [
                arg
                for arg in bazel_build_cmds[0]
                if arg != "--nobuild_event_json_file_path_conversion" and not arg.startswith("--build_event_json_file=")
            ]
            self.assertEqual(normalized_preload, normalized_build)


class BazelServerMcpPreloadTests(unittest.TestCase):
    def test_preload_runs_once_per_pid_and_reruns_on_pid_change(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            output_base = root / "output_base"
            output_base.mkdir()
            current_pid = [101]
            preload_cmds: list[list[str]] = []

            def fake_run(cmd, **kwargs):
                res = MagicMock()
                res.returncode = 0
                res.stderr = ""
                if cmd[0] == "fake-bazel":
                    res.stdout = f"server_pid: {current_pid[0]}\noutput_base: {output_base}\n"
                else:
                    preload_cmds.append(cmd)
                    res.stdout = ""
                return res

            manager = bazel_server_mcp.BazelServerManager({"host": root}, repo_root=REPO_ROOT)

            with (
                patch.object(bazel_server_mcp, "find_bazel", return_value="fake-bazel"),
                patch.object(bazel_server_mcp, "pid_alive", return_value=True),
                patch.object(bazel_server_mcp, "read_pid_from_output_base", side_effect=lambda _: current_pid[0]),
                patch.object(bazel_server_mcp.subprocess, "run", side_effect=fake_run),
            ):
                self.assertFalse(manager.status()["projects"][0]["preloaded"])

                info = manager.start("host")
                self.assertEqual(info["server_pid"], 101)
                self.assertFalse(manager.status()["projects"][0]["preloaded"])

                first = manager.ensure_preloaded("host", ["engrave_mcp"], server_pid=info["server_pid"])
                self.assertEqual(first, 101)
                self.assertEqual(
                    preload_cmds,
                    [
                        [
                            sys.executable,
                            str(REPO_ROOT / "scripts/bbuild.py"),
                            "--profile",
                            "release",
                            "preload",
                            "engrave_mcp",
                        ]
                    ],
                )
                self.assertTrue(manager.status()["projects"][0]["preloaded"])

                # Same server_pid: must not re-run preload.
                second = manager.ensure_preloaded("host", ["engrave_mcp"])
                self.assertIsNone(second)
                self.assertEqual(len(preload_cmds), 1)
                self.assertTrue(manager.status()["projects"][0]["preloaded"])

                # JVM restarted with a new PID: status flips to False and preload re-runs once.
                current_pid[0] = 202
                self.assertFalse(manager.status()["projects"][0]["preloaded"])

                third = manager.ensure_preloaded("host", ["engrave_mcp"])
                self.assertEqual(third, 202)
                self.assertEqual(len(preload_cmds), 2)
                self.assertTrue(manager.status()["projects"][0]["preloaded"])

    def test_keepalive_preload_handles_failure_without_crashing(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            output_base = root / "output_base"
            output_base.mkdir()
            should_fail = [True]
            preload_cmds: list[list[str]] = []

            def fake_run(cmd, **kwargs):
                res = MagicMock()
                if cmd[0] == "fake-bazel":
                    res.returncode = 0
                    res.stdout = f"server_pid: 303\noutput_base: {output_base}\n"
                    res.stderr = ""
                else:
                    preload_cmds.append(cmd)
                    res.returncode = 1 if should_fail[0] else 0
                    res.stdout = ""
                    res.stderr = "simulated preload failure" if should_fail[0] else ""
                return res

            manager = bazel_server_mcp.BazelServerManager({"host": root}, repo_root=REPO_ROOT)
            stderr_buf = io.StringIO()

            with (
                patch.object(bazel_server_mcp, "find_bazel", return_value="fake-bazel"),
                patch.object(bazel_server_mcp, "pid_alive", return_value=True),
                patch.object(bazel_server_mcp, "read_pid_from_output_base", return_value=303),
                patch.object(bazel_server_mcp.subprocess, "run", side_effect=fake_run),
                patch.object(bazel_server_mcp.sys, "stderr", stderr_buf),
            ):
                stop_event = threading.Event()
                thread = bazel_server_mcp.start_keepalive_thread(
                    manager,
                    ["host"],
                    interval_secs=0,
                    stop_event=stop_event,
                    preload=True,
                )
                assert thread is not None
                thread.join(timeout=5)
                self.assertFalse(thread.is_alive())
                self.assertIn("failed to preload host", stderr_buf.getvalue())
                self.assertFalse(manager.status()["projects"][0]["preloaded"])

                # A subsequent tick recovers once preload succeeds.
                should_fail[0] = False
                thread2 = bazel_server_mcp.start_keepalive_thread(
                    manager,
                    ["host"],
                    interval_secs=0,
                    stop_event=threading.Event(),
                    preload=True,
                )
                assert thread2 is not None
                thread2.join(timeout=5)
                self.assertFalse(thread2.is_alive())
                self.assertTrue(manager.status()["projects"][0]["preloaded"])
                self.assertEqual(
                    preload_cmds[-1],
                    [sys.executable, str(REPO_ROOT / "scripts/bbuild.py"), "--profile", "release", "preload"],
                )

    def test_sanitize_bazel_env_strips_sill_root_from_windows_path(self):
        import _bazel_common

        raw = {
            "SILL_TOOLS_DIR": r"D:\Scoop\apps\sill\0.6.4\tools",
            "PATH": r"D:\Scoop\apps\sill\0.6.4;D:\Scoop\apps\sill\0.6.4\tools;C:\Windows\System32",
        }
        cleaned = _bazel_common.sanitize_bazel_env(raw, is_windows=True)
        self.assertEqual(cleaned["PATH"], r"D:\Scoop\apps\sill\0.6.4\tools;C:\Windows\System32")

        # Explicit BAZEL_SH is respected without mutating PATH.
        explicit = dict(raw, BAZEL_SH=r"D:\msys64\usr\bin\bash.exe")
        self.assertEqual(_bazel_common.sanitize_bazel_env(explicit, is_windows=True)["PATH"], raw["PATH"])

        # Non-Windows is untouched.
        self.assertEqual(_bazel_common.sanitize_bazel_env(raw, is_windows=False)["PATH"], raw["PATH"])


if __name__ == "__main__":
    sys.exit(unittest.main())
