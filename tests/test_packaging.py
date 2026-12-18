"""Exercise the notice and binary dependency checks used by the native packagers."""

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))

from _package_common import (  # noqa: E402
    collect_package_notices,
    validate_soundfont,
)
from package_linux import (  # noqa: E402
    is_host_runtime,
    parse_glibc_symbol_versions,
    parse_ldd,
    validate_host_only_dependencies,
)
from package_windows import is_msvc_runtime_dll  # noqa: E402


def write_fixture(path: Path, contents: str = "") -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(contents, encoding="utf-8")
    return path


class StaticNoticeTests(unittest.TestCase):
    def test_notices_use_canonical_paths(self):
        notices = collect_package_notices(ROOT, ROOT / "vendor/engrave")
        destinations = [destination for _, _, destination in notices]
        self.assertEqual(len(destinations), len({destination.casefold() for destination in destinations}))
        self.assertTrue(
            {
                "LICENSE",
                "NOTICE",
                "LLVM_LICENSE.txt",
                "MINGW_W64_COPYING.txt",
                "engine-LICENSE.txt",
                "engine-NOTICE",
                "FluidR3Mono_License.md",
                "freetype/FTL.TXT",
                "deps/loia/LICENSE",
                "deps/loia/THIRD_PARTY.md",
                "deps/cairo/COPYING",
                "deps/cairo/COPYING-LGPL-2.1",
                "deps/cairo/COPYING-MPL-1.1",
                "deps/fluidsynth/LICENSE",
                "deps/harfbuzz/COPYING",
                "deps/harfbuzz/hb-ucd-COPYING",
                "deps/harfbuzz/ms-use-COPYING",
                "deps/libpng/LICENSE",
                "deps/pixman/COPYING",
                "deps/stb_vorbis/LICENSE",
                "deps/zlib/LICENSE",
                "engine/kors_logger-LICENSE",
                "engine/mnxdom-LICENSE",
                "thirdparty-beatroot-COPYING",
                "engine-THIRD_PARTY_NOTICES.md",
                "font-OFL.txt",
                "font-smufl-README.md",
            }.issubset(destinations)
        )
        codecs = {destination for _, source, destination in notices if source.is_relative_to(ROOT / "licenses/codecs")}
        self.assertEqual(
            codecs,
            {
                "codecs/flac/COPYING.FDL",
                "codecs/flac/COPYING.GPL",
                "codecs/flac/COPYING.LGPL",
                "codecs/flac/COPYING.Xiph",
                "codecs/lame/COPYING",
                "codecs/lame/LICENSE",
                "codecs/opus/COPYING",
                "codecs/opusenc/COPYING",
                "codecs/opusenc/RESAMPLE-COPYING",
            },
        )
        for destination in destinations:
            self.assertFalse(destination.startswith("runtime/"), destination)
            self.assertNotIn("gplv2.txt", destination.casefold())
            self.assertNotIn("fdk-aac", destination.casefold())

    def test_requires_engine_license_txt(self):
        with tempfile.TemporaryDirectory() as temporary:
            engine = Path(temporary) / "engrave"
            write_fixture(engine / "LICENSE-unrelated", "not the engine license")
            with self.assertRaisesRegex(RuntimeError, r"Missing required package notice: .*LICENSE\.txt"):
                collect_package_notices(ROOT, engine)

    def test_requires_engine_notice(self):
        with tempfile.TemporaryDirectory() as temporary:
            engine = Path(temporary) / "engrave"
            write_fixture(engine / "LICENSE.txt", "gplv3")
            with self.assertRaisesRegex(RuntimeError, r"Missing required package notice: .*NOTICE"):
                collect_package_notices(ROOT, engine)

    def test_soundfont_validation(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            impostor = write_fixture(root / "FluidR3Mono_GM.sf3", "not fluidr3mono")
            custom = write_fixture(root / "Custom.sf2", "sf2")
            custom_license = write_fixture(root / "CUSTOM-LICENSE.txt", "MIT")

            self.assertEqual(validate_soundfont(None, None), [])
            self.assertEqual(
                validate_soundfont(custom, custom_license),
                [("soundfont", custom_license, "soundfont-CUSTOM-LICENSE.txt")],
            )
            with self.assertRaisesRegex(RuntimeError, "requires --soundfont-license"):
                validate_soundfont(impostor, None)
            with self.assertRaisesRegex(RuntimeError, "requires --soundfont"):
                validate_soundfont(None, custom_license)
            with self.assertRaisesRegex(RuntimeError, "not a regular file"):
                validate_soundfont(root / "missing.sf3", None)
            with self.assertRaisesRegex(RuntimeError, "requires --soundfont-license"):
                validate_soundfont(custom, None)
            with self.assertRaisesRegex(RuntimeError, "SoundFont license is not a regular file"):
                validate_soundfont(custom, root / "missing.txt")


class NativeDependencyCheckTests(unittest.TestCase):
    def test_windows_msvc_runtime_filter(self):
        self.assertTrue(is_msvc_runtime_dll("VCRUNTIME140.dll"))
        self.assertTrue(is_msvc_runtime_dll("vcruntime140_1.dll"))
        self.assertTrue(is_msvc_runtime_dll("msvcp140_1.dll"))
        self.assertTrue(is_msvc_runtime_dll("concrt140.dll"))
        self.assertFalse(is_msvc_runtime_dll("cairo.dll"))
        self.assertFalse(is_msvc_runtime_dll("kernel32.dll"))

    def test_linux_ldd_allows_glibc_only_and_rejects_thirdparty_so(self):
        sample = "\n".join(
            [
                "\tlinux-vdso.so.1 (0x00007fff00000000)",
                "\tlibm.so.6 => /lib/x86_64-linux-gnu/libm.so.6 (0x00007f0000100000)",
                "\tlibpthread.so.0 => /lib/x86_64-linux-gnu/libpthread.so.0 (0x00007f0000200000)",
                "\tlibc.so.6 => /lib/x86_64-linux-gnu/libc.so.6 (0x00007f0000300000)",
                "\t/lib64/ld-linux-x86-64.so.2 (0x00007f0000400000)",
            ]
        )
        entries = parse_ldd(sample, Path("engrave-mcp"))
        validate_host_only_dependencies(entries, Path("engrave-mcp"))
        self.assertTrue(all(is_host_runtime(soname) for soname, _ in entries))

        bad_entries = parse_ldd(
            sample + "\n\tlibcairo.so.2 => /opt/pixi/lib/libcairo.so.2 (0x00007f0000500000)",
            Path("engrave-mcp"),
        )
        with self.assertRaisesRegex(RuntimeError, r"Unexpected non-glibc dependency.*libcairo\.so\.2"):
            validate_host_only_dependencies(bad_entries, Path("engrave-mcp"))

    def test_linux_glibc_symbol_version_parsing(self):
        readelf_sample = "\n".join(
            [
                "Version needs section '.gnu.version_r' contains 2 entries:",
                "  000000: Version: 1  File: libm.so.6  Cnt: 2",
                "  0x0010:   Name: GLIBC_2.2.5  Flags: none  Version: 3",
                "  0x0020:   Name: GLIBC_2.17  Flags: none  Version: 4",
                "  0x0030: Version: 1  File: libc.so.6  Cnt: 3",
                "  0x0040:   Name: GLIBC_2.14  Flags: none  Version: 5",
                "  0x0050:   Name: GLIBC_2.3.2  Flags: none  Version: 6",
                "  0x0060:   Name: GLIBC_2.2.5  Flags: none  Version: 2",
            ]
        )
        parsed = parse_glibc_symbol_versions(readelf_sample, Path("engrave-mcp"))
        self.assertEqual(parsed["max_required_glibc"], "2.17")
        self.assertEqual(
            parsed["required_glibc_symbols"],
            ["GLIBC_2.2.5", "GLIBC_2.3.2", "GLIBC_2.14", "GLIBC_2.17"],
        )

        objdump_sample = "\n".join(
            [
                "Version References:",
                "  required from libc.so.6:",
                "    0x09691a75 0x00 02 GLIBC_2.2.5",
                "    0x0d696917 0x00 04 GLIBC_2.17",
            ]
        )
        self.assertEqual(
            parse_glibc_symbol_versions(objdump_sample, Path("engrave-mcp")),
            {"max_required_glibc": "2.17", "required_glibc_symbols": ["GLIBC_2.2.5", "GLIBC_2.17"]},
        )

        with self.assertRaisesRegex(RuntimeError, r"No GLIBC_\* symbol version requirements"):
            parse_glibc_symbol_versions("Version needs section is empty", Path("engrave-mcp"))


if __name__ == "__main__":
    unittest.main()
