"""Regression checks for the native public-header boundary."""

import tempfile
import unittest
from pathlib import Path

from engrave_mcp_testing.native_includes import audit


class IncludeBoundaryTest(unittest.TestCase):
    def test_public_and_host_headers_only(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            native = root / "native"
            public = root / "public"
            native.mkdir()
            (public / "engrave").mkdir(parents=True)
            (public / "engrave/engine.h").touch()
            (native / "local.h").touch()
            source = native / "test.cpp"
            source.write_text(
                '#include "local.h"\n#include <engrave/engine.h>\n'
                "#include <loia/fn.h>\n#include <loia/vec.h>\n"
                "#include <loia/hash_map.h>\n#include <loia/variant.h>\n#include <loia/dyn.h>\n"
            )
            self.assertEqual(audit(native, public), [])
            for include in (
                '"engrave/src/api/state.h"',
                "<engraving/dom/score.h>",
                "<muse/framework/global.h>",
                '"../internal.h"',
                "<engrave/../internal.h>",
                "<engrave/fs_win32.h>",
                "<global/types.h>",
                "<algorithm>",
                "<array>",
                "<assert.h>",
                "<asio.hpp>",
                "<asio/awaitable.hpp>",
                "<atomic>",
                "<bit>",
                "<bitset>",
                "<boost/asio.hpp>",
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
                source.write_text(f"#include {include}\n")
                self.assertEqual(len(audit(native, public)), 1, include)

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

    def test_c_headers_allowed_and_platform_headers_forbidden_in_headers(self):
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

            hdr = native / "bad.h"
            for plat in ("<windows.h>", "<fcntl.h>", "<sys/stat.h>", "<unistd.h>"):
                hdr.write_text(f"#include {plat}\n", encoding="utf-8")
                errs = audit(native, public)
                self.assertEqual(len(errs), 1, plat)
                self.assertIn("platform header", errs[0])


if __name__ == "__main__":
    unittest.main()
