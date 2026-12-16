"""Unit tests for host repository static rules and build-input invariants."""

from __future__ import annotations

import tempfile
import unittest
from pathlib import Path

from engrave_mcp_testing.native_includes import audit as audit_native_includes
from engrave_mcp_testing.repo_rules import (
    audit_cpp_tree,
    audit_doc_source_paths,
    audit_markdown_links,
    audit_python_test_boundaries,
    audit_repo,
)

REPO_ROOT = Path(__file__).resolve().parents[1]


class RepoRulesTest(unittest.TestCase):
    def test_live_repository_is_clean(self) -> None:
        self.assertEqual(audit_repo(REPO_ROOT), [])

    def test_cpp_rules_accept_valid_loia_code(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            native = Path(directory) / "engrave_mcp"
            native.mkdir()
            (native / "good.h").write_text(
                "#pragma once\n"
                "#include <loia/string.h>\n"
                "enum struct Mode : unsigned char { A, B };\n"
                "template <class T, typename U>\n"
                "struct Boxed {\n"
                "    // class Foo virtual const_cast dynamic_cast<T>(p) typeid(T) (void)x std::vector<int>\n"
                '    const char *msg = "class Foo virtual const_cast dynamic_cast typeid (void)x std::string";\n'
                '    const char *raw = R"delim(class Bar; virtual void f(); dynamic_cast<Bar*>(p); typeid(Bar);)delim";\n'
                "    int count = 1'000'000;\n"
                "    friend bool operator==(const Boxed &, const Boxed &) noexcept = default;\n"
                "};\n"
                "inline void ignore_it(int x) { loia::ignore = x; }\n",
                encoding="utf-8",
            )
            (native / "impl.cpp").write_text("module demo;\nnamespace {\nint helper = 0;\n}\n", encoding="utf-8")
            self.assertEqual(audit_cpp_tree(native), [])

    def test_mutable_member_and_lambda(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            native = Path(directory)
            (native / "field.cpp").write_text(
                "struct A { mutable /* field */\n int n; }; // mutable int ignored;\n"
                "auto fn = [x = 0]() mutable noexcept -> int { return ++x; };\n"
                'auto other = []() mutable {}; const char *s = "mutable int n;";\n',
                encoding="utf-8",
            )
            errors = audit_cpp_tree(native)
            self.assertEqual(len(errors), 1, errors)
            self.assertIn("field.cpp:1: forbidden 'mutable' data member", errors[0])

    def test_const_cast_has_no_host_exceptions(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            native = Path(directory) / "engrave_mcp"
            native.mkdir()
            for name in ("zipcontainer.cpp", "test_environment.cpp", "view.cppm"):
                (native / name).write_text(
                    'const char *s = "const_cast"; // const_cast\n'
                    "auto p = const_cast /* split */\n    <Widget *>(source);\n",
                    encoding="utf-8",
                )
            errors = audit_cpp_tree(native)
            self.assertEqual(len(errors), 3, errors)
            self.assertTrue(all(":2: forbidden 'const_cast'" in error for error in errors))

    def test_raw_new_and_delete_rejected_while_defaulted_delete_accepted(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            native = Path(directory) / "engrave_mcp"
            native.mkdir()
            (native / "ok.h").write_text(
                "#pragma once\n"
                "struct Handle {\n"
                "    Handle(const Handle &) = delete;\n"
                "    Handle &operator=(const Handle &) = /* split */\n        delete;\n"
                "    void delete_entry();\n"
                '    const char *doc = "new T; delete p;"; // new T; delete p;\n'
                "};\n",
                encoding="utf-8",
            )
            (native / "bad_new.cpp").write_text("void f() { auto *p = new int(1); }\n", encoding="utf-8")
            (native / "bad_delete.cpp").write_text("void f(int *p) { delete p; }\n", encoding="utf-8")
            (native / "bad_delete_array.cpp").write_text("void f(int *p) { delete[] p; }\n", encoding="utf-8")
            errors = audit_cpp_tree(native)
            self.assertEqual(len(errors), 3, errors)
            self.assertTrue(any("bad_new.cpp:1: forbidden raw 'new'" in e for e in errors), errors)
            self.assertTrue(any("bad_delete.cpp:1: forbidden raw 'delete'" in e for e in errors), errors)
            self.assertTrue(any("bad_delete_array.cpp:1: forbidden raw 'delete'" in e for e in errors), errors)

    def test_cpp_rules_reject_violations(self) -> None:
        cases = {
            "missing_pragma_once.h": "struct A {};\n",
            "guard.h": "#pragma once\n#ifndef GUARD_H\n#define GUARD_H\nstruct A {};\n#endif\n",
            "virtual.cpp": "struct Base { virtual ~Base() = default; };\n",
            "dynamic_cast.cpp": "struct A {}; void f(A *p) { auto *q = dynamic_cast<A *>(p); }\n",
            "typeid.cpp": "void f() { const auto &t = typeid(int); }\n",
            "custom_class.cpp": "class Widget { public: int x = 0; };\n",
            "enum_class.cpp": "enum class Mode : unsigned char { A, B };\n",
            "typedef_cpp.cpp": "typedef int MyInt;\n",
            "null_macro.cpp": "int *p = NULL;\n",
            "qt_type.cpp": "QString s;\n",
            "qt_real.cpp": "qreal x = 1.0;\n",
            "qt_abs.cpp": "auto y = qAbs(-1);\n",
            "qt_floor.cpp": "auto y = qFloor(1.5);\n",
            "qt_round.cpp": "auto y = qRound(1.5);\n",
            "qt_fuzzy.cpp": "bool eq = qFuzzyCompare(1.0, 1.0);\n",
            "legacy_uint.cpp": "uint n = 0;\n",
            "legacy_uchar.cpp": "uchar b = 0;\n",
            "legacy_ulong.cpp": "ulong n = 0;\n",
            "legacy_ushort.cpp": "ushort n = 0;\n",
            "void_cast.cpp": "void f(int x) { (void)x; }\n",
            "spaceship.cpp": "struct K { int a; auto operator<=>(const K &) const = default; };\n",
            "banned_std.cpp": 'void f() { std::vector<int> v; std::string s; auto *p = std::getenv("X"); }\n',
            "pragma_once.cppm": "module;\n#pragma once\nexport module demo;\nexport struct A {};\n",
            "pragma_once.ixx": "#pragma once\nexport module demo.ixx;\n",
            "pragma_once.ccm": "#pragma once\nexport module demo.ccm;\n",
            "virtual_mod.cppm": "export module demo.v;\nexport struct Base { virtual ~Base() = default; };\n",
            "anon_namespace.cppm": "export module demo.an;\nnamespace {\nint hidden = 0;\n}\n",
            "anon_namespace.ixx": "export module demo.an.ixx;\nnamespace{ int hidden = 0; }\n",
            "banned_std.cppm": "export module demo.s;\nexport void f() { std::string s; }\n",
            "import_std.cpp": "import std;\nint f() { return 0; }\n",
            "import_std_compat.cppm": "export module demo.sc;\nimport std.compat;\n",
            "export_import_std.cppm": "export module demo.es;\nexport import std;\n",
            "import_header_unit.cpp": "import <vector>;\nint f() { return 0; }\n",
            "export_import_header_unit.cppm": "export module demo.hu;\nexport import <string>;\n",
            "import_quoted_header_unit.cpp": 'import "foo.h";\nint f() { return 0; }\n',
            "export_import_quoted_header_unit.cppm": 'export module demo.qhu;\nexport import "dir/bar.h";\n',
        }
        for filename, content in cases.items():
            with self.subTest(filename=filename), tempfile.TemporaryDirectory() as directory:
                native = Path(directory) / "engrave_mcp"
                native.mkdir()
                (native / filename).write_text(content, encoding="utf-8")
                errors = audit_cpp_tree(native)
                self.assertTrue(errors, f"expected violation for {filename}")

    def test_cpp_module_interfaces_accepted_without_pragma_once_and_reject_platform_headers(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            native = root / "engrave_mcp"
            public = root / "public"
            native.mkdir()
            public.mkdir()
            for ext in (".cppm", ".ixx", ".ccm"):
                mod = native / f"clean{ext}"
                mod.write_text(
                    "export module engrave.sample;\n"
                    "import loia.core;\n"
                    '// import std; import <vector>; import "comment.h";\n'
                    'export const char *kNote = "import std.compat; import <string>; import \\"str.h\\";";\n'
                    'export const char *kRaw = R"(\nimport "raw.h";\n)";\n'
                    "export struct Sample { int value = 0; };\n",
                    encoding="utf-8",
                )
            self.assertEqual(audit_cpp_tree(native), [])
            self.assertEqual(audit_native_includes(native, public), [])

            for ext in (".cppm", ".ixx", ".ccm"):
                with self.subTest(ext=ext):
                    bad = native / f"bad_plat{ext}"
                    bad.write_text("module;\n#include <windows.h>\nexport module engrave.bad;\n", encoding="utf-8")
                    errs = audit_native_includes(native, public)
                    self.assertEqual(len(errs), 1)
                    self.assertIn("platform header", errs[0])
                    bad.unlink()

    def test_python_integration_boundaries(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            integ = Path(directory) / "integration"
            integ.mkdir()
            (integ / "test_good.py").write_text("from engrave_mcp_testing.paths import REPO_ROOT\n", encoding="utf-8")
            self.assertEqual(audit_python_test_boundaries(integ), [])

            (integ / "__init__.py").write_text("", encoding="utf-8")
            (integ / "test_bad.py").write_text("import test_good\nfrom test_other import helper\n", encoding="utf-8")
            errors = audit_python_test_boundaries(integ)
            self.assertEqual(len(errors), 3)

    def test_markdown_link_integrity(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "docs").mkdir()
            (root / "docs/real.md").write_text("# Real\n", encoding="utf-8")
            doc = root / "README.md"
            doc.write_text(
                "[ok](docs/real.md#sec)\n"
                "[url](https://example.com)\n"
                "```\n[code](does/not/exist.md)\n```\n"
                "`[inline](also/ignored.md)`\n",
                encoding="utf-8",
            )
            self.assertEqual(audit_markdown_links(root, [doc]), [])

            doc.write_text("[broken](docs/missing.md)\n", encoding="utf-8")
            errors = audit_markdown_links(root, [doc])
            self.assertEqual(len(errors), 1)

    def test_doc_source_paths(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "scripts").mkdir()
            (root / "scripts/bbuild.py").write_text("", encoding="utf-8")
            (root / "docs").mkdir()
            doc = root / "docs/guide.md"
            doc.write_text(
                "Run `scripts/bbuild.py` or `../scripts/bbuild.py`; import `engrave.fs`, see `docs/*.py`,\n"
                "`tools.json`, `a/b c.py`, and `engrave_mcp/gone.cppm`.\n"
                "```\n`engrave_mcp/fenced.cpp`\n```\n",
                encoding="utf-8",
            )
            errors = audit_doc_source_paths(root, [doc])
            self.assertEqual(errors, [f"{doc}:2: documented path 'engrave_mcp/gone.cppm' does not exist"])

    def test_doc_source_paths_are_opt_in(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "README.md").write_text("See `scripts/missing.py`.\n", encoding="utf-8")
            self.assertEqual(audit_repo(root), [])
            self.assertEqual(len(audit_repo(root, doc_paths=True)), 1)


if __name__ == "__main__":
    unittest.main()
