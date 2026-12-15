"""Regression checks for the native public-module and include boundary."""

import tempfile
import unittest
from pathlib import Path

from engrave_mcp_testing.native_includes import audit


class IncludeBoundaryTest(unittest.TestCase):
    def test_public_modules_and_macro_headers_only(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            native = root / "native"
            public = root / "public"
            native.mkdir()
            public.mkdir()
            (public / "engrave.cppm").write_text("export module engrave;\n", encoding="utf-8")
            (public / "fs.cppm").write_text("export module engrave.fs;\n", encoding="utf-8")
            (public / "testing_write470.cppm").write_text("export module engrave.testing;\n", encoding="utf-8")
            source = native / "test.cpp"
            source.write_text(
                "#include <loia/macros/assert.h>\n"
                "#include <loia/macros/try.h>\n"
                "#include <loia/macros/test.h>\n"
                "import engrave;\n"
                "import engrave.fs;\n"
                "import engrave.testing;\n"
                "import engrave_mcp.types;\n"
                "import :part;\n"
                "import loia.core;\n"
                "import loia.json;\n"
                "import loia.reflect;\n",
                encoding="utf-8",
            )
            self.assertEqual(audit(native, public), [])
            for include in (
                '"local.h"',
                '"engrave/src/api/state.h"',
                "<engrave/engine.h>",
                "<engrave/fs.h>",
                "<engrave/fs_win32.h>",
                "<engraving/dom/score.h>",
                "<muse/framework/global.h>",
                '"../internal.h"',
                "<engrave/../internal.h>",
                "<global/types.h>",
                "<loia/fn.h>",
                "<loia/vec.h>",
                "<algorithm>",
                "<array>",
                "<assert.h>",
                "<asio.hpp>",
                "<atomic>",
                "<bit>",
                "<bitset>",
                "<cassert>",
                "<cctype>",
                "<cerrno>",
                "<cfloat>",
                "<charconv>",
                "<climits>",
                "<cmath>",
                "<compare>",
                "<complex>",
                "<concepts>",
                "<coroutine>",
                "<csignal>",
                "<cstddef>",
                "<cstdint>",
                "<cstdio>",
                "<cstdlib>",
                "<cstring>",
                "<ctime>",
                "<deque>",
                "<initializer_list>",
                "<iterator>",
                "<limits>",
                "<list>",
                "<map>",
                "<memory>",
                "<new>",
                "<numeric>",
                "<ostream>",
                "<queue>",
                "<random>",
                "<ranges>",
                "<regex>",
                "<set>",
                "<span>",
                "<stack>",
                "<stddef.h>",
                "<stdint.h>",
                "<stdio.h>",
                "<string.h>",
                "<inttypes.h>",
                "<limits.h>",
                "<float.h>",
                "<stop_token>",
                "<string>",
                "<system_error>",
                "<tuple>",
                "<type_traits>",
                "<typeinfo>",
                "<unordered_map>",
                "<unordered_set>",
                "<utility>",
                "<variant>",
                "<functional>",
                "<filesystem>",
                "<vector>",
                "<string_view>",
                "<optional>",
                "<expected>",
                "<format>",
                "<thread>",
                "<mutex>",
                "<condition_variable>",
                "<chrono>",
                "<sstream>",
                "<iostream>",
                "<gtl/btree.hpp>",
                "<ankerl/unordered_dense.h>",
                "<amc/flatset.hpp>",
                "<dyn/dyn.h>",
                "HEADER_MACRO",
            ):
                source.write_text(f"#include {include}\n", encoding="utf-8")
                self.assertEqual(len(audit(native, public)), 1, include)

            for bad_import in (
                "engrave.base",
                "engrave.draw",
                "engrave.audio",
                "engrave.score.dom",
                "engrave.score.types",
                "engrave.render",
                "engrave.io.mnx",
                "engrave.io.mnx.model",
                "engrave.api.internal",
                "engrave.api.internal.audio",
                "std",
                "std.compat",
                "<vector>",
                '"local.h"',
                '"dir/foo bar.h"',
            ):
                source.write_text(f"import {bad_import};\n", encoding="utf-8")
                self.assertEqual(len(audit(native, public)), 1, bad_import)
                source.write_text(f"export import {bad_import};\n", encoding="utf-8")
                self.assertEqual(len(audit(native, public)), 1, f"export {bad_import}")

            source.write_text('#include "local.h"\n', encoding="utf-8")
            errs = audit(native, public)
            self.assertEqual(len(errs), 1)
            self.assertIn("forbidden or unknown include 'local.h'", errs[0])

            source.write_text(
                '// #include "commented.h"\n'
                '// import "commented.h";\n'
                'const char *s = R"(\n#include "raw.h"\nimport "raw.h";\n)";\n'
                'const char *t = "import \\"quoted.h\\";";\n',
                encoding="utf-8",
            )
            self.assertEqual(audit(native, public), [])

    def test_boundary_allowlist_is_scoped_to_named_file(self):
        from unittest import mock

        with (
            tempfile.TemporaryDirectory() as directory,
            mock.patch.dict(
                "engrave_mcp_testing.native_includes.ALLOWED_FILE_SYSTEM_HEADERS",
                {"bridge.h": frozenset({"string_view"})},
                clear=True,
            ),
        ):
            root = Path(directory)
            native = root / "native"
            public = root / "public"
            native.mkdir()
            public.mkdir()
            bridge_h = native / "bridge.h"
            bridge_h.write_text("#include <string_view>\n", encoding="utf-8")
            self.assertEqual(audit(native, public), [])

            bridge_h.write_text("#include <vector>\n", encoding="utf-8")
            self.assertEqual(len(audit(native, public)), 1)

    def test_c_headers_allowed_and_platform_headers_forbidden_in_interfaces(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            native = root / "native"
            public = root / "public"
            native.mkdir()
            public.mkdir()

            impl = native / "impl.cpp"
            impl.write_text(
                "#include <errno.h>\n#include <signal.h>\n"
                "#include <stdlib.h>\n#include <windows.h>\n#include <unistd.h>\n",
                encoding="utf-8",
            )
            self.assertEqual(audit(native, public), [])

            for iface_name in ("bad.h", "bad.cppm"):
                iface = native / iface_name
                for plat in ("<windows.h>", "<fcntl.h>", "<sys/stat.h>", "<unistd.h>"):
                    iface.write_text(f"module;\n#include {plat}\nexport module demo;\n", encoding="utf-8")
                    errs = audit(native, public)
                    self.assertEqual(len(errs), 1, f"{iface_name}: {plat}")
                    self.assertIn("platform header", errs[0])
                iface.unlink()


if __name__ == "__main__":
    unittest.main()
