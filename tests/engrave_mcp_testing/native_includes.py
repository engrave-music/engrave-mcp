"""Shared native includes and C++23 module-import boundary helpers."""

from __future__ import annotations

import re
from pathlib import Path, PurePosixPath

from engrave_mcp_testing.repo_rules import strip_cpp_comments_and_strings, strip_cpp_comments_for_directives

DIRECTIVE = re.compile(r"^\s*#\s*include\b(.*)$")
LITERAL = re.compile(r'^\s*([<"])([^">]+)([">])')
IMPORT_DIRECTIVE = re.compile(r'^\s*(?:export\s+)?import\s+("[^"]+"|<[^>]+>|[^;\s]+)\s*;')
EXPORT_MODULE_DECL = re.compile(r"^\s*export\s+module\s+([A-Za-z_][A-Za-z0-9_.]*)\s*;", re.MULTILINE)


# STL headers banned in host code in favor of @loia and engrave.fs.
FORBIDDEN_STL_HEADERS = frozenset(
    {
        "algorithm",
        "any",
        "array",
        "atomic",
        "barrier",
        "bit",
        "bitset",
        "cassert",
        "cctype",
        "cerrno",
        "cfenv",
        "cfloat",
        "charconv",
        "chrono",
        "cinttypes",
        "ciso646",
        "climits",
        "clocale",
        "cmath",
        "codecvt",
        "compare",
        "complex",
        "concepts",
        "condition_variable",
        "coroutine",
        "csetjmp",
        "csignal",
        "cstdarg",
        "cstddef",
        "cstdint",
        "cstdio",
        "cstdlib",
        "cstring",
        "ctgmath",
        "ctime",
        "cuchar",
        "cwchar",
        "cwctype",
        "deque",
        "exception",
        "execution",
        "expected",
        "filesystem",
        "format",
        "forward_list",
        "fstream",
        "functional",
        "future",
        "initializer_list",
        "iomanip",
        "ios",
        "iosfwd",
        "iostream",
        "istream",
        "iterator",
        "latch",
        "limits",
        "list",
        "locale",
        "map",
        "mdspan",
        "memory",
        "memory_resource",
        "mutex",
        "new",
        "numbers",
        "numeric",
        "optional",
        "ostream",
        "print",
        "queue",
        "random",
        "ranges",
        "ratio",
        "regex",
        "scoped_allocator",
        "semaphore",
        "set",
        "shared_mutex",
        "source_location",
        "span",
        "spanstream",
        "sstream",
        "stack",
        "stacktrace",
        "stdexcept",
        "stdfloat",
        "stop_token",
        "streambuf",
        "string",
        "string_view",
        "strstream",
        "syncstream",
        "system_error",
        "thread",
        "tuple",
        "type_traits",
        "typeindex",
        "typeinfo",
        "unordered_map",
        "unordered_set",
        "utility",
        "valarray",
        "variant",
        "vector",
        "version",
    }
)

# Minimal per-file allowlist for genuine STL boundary bridges (relative POSIX path under native root).
ALLOWED_FILE_SYSTEM_HEADERS: dict[str, frozenset[str]] = {}

# Pure-#define @loia companion macro headers allowed in .cpp GMFs (legacy <loia/*.h> headers are retired).
ALLOWED_LOIA_MACRO_HEADERS = frozenset(
    {
        "loia/macros/assert.h",
        "loia/macros/test.h",
        "loia/macros/try.h",
    }
)

# Standard C headers allowed in host code (stdint.h, stddef.h, inttypes.h,
# limits.h, and float.h are banned in favor of loia.core).
SYSTEM_HEADERS = frozenset(
    [
        "errno.h",
        "fenv.h",
        "signal.h",
        "stdarg.h",
        "stdlib.h",
        "time.h",
    ]
)

# OS/platform headers: allowed only in implementation (.c/.cpp) files, never in interfaces.
PLATFORM_HEADERS = frozenset(
    [
        "Windows.h",
        "windows.h",
        "fcntl.h",
        "io.h",
        "poll.h",
        "spawn.h",
        "unistd.h",
        "sys/prctl.h",
        "sys/wait.h",
        "sys/stat.h",
        "aclapi.h",
        "sddl.h",
    ]
)

HEADER_EXTENSIONS = frozenset({".h", ".hh", ".hpp", ".hxx", ".inl"})
MODULE_INTERFACE_EXTENSIONS = frozenset({".cppm", ".ixx", ".ccm"})
INTERFACE_EXTENSIONS = HEADER_EXTENSIONS | MODULE_INTERFACE_EXTENSIONS

assert SYSTEM_HEADERS.isdisjoint(FORBIDDEN_STL_HEADERS)
assert PLATFORM_HEADERS.isdisjoint(FORBIDDEN_STL_HEADERS)
assert PLATFORM_HEADERS.isdisjoint(SYSTEM_HEADERS)


def _discover_public_modules(public: Path) -> frozenset[str]:
    """Return exported primary module names declared in public/*.cppm."""
    modules: set[str] = set()
    if not public.is_dir():
        return frozenset()
    for mod_file in sorted(public.rglob("*.cppm")):
        stripped = strip_cpp_comments_and_strings(mod_file.read_text(encoding="utf-8"))
        for match in EXPORT_MODULE_DECL.finditer(stripped):
            modules.add(match.group(1))
    return frozenset(modules)


def _is_allowed_module_import(target: str, public_modules: frozenset[str]) -> bool:
    if target.startswith(":"):
        return True
    if target in public_modules:
        return True
    if target == "loia" or target.startswith("loia."):
        return True
    if target == "engrave_mcp" or target.startswith("engrave_mcp."):
        return True
    return False


def audit(native: Path, public: Path) -> list[str]:
    errors = []
    extensions = {
        ".h",
        ".hh",
        ".hpp",
        ".hxx",
        ".inl",
        ".c",
        ".cc",
        ".cpp",
        ".cxx",
        ".m",
        ".mm",
        ".ixx",
        ".cppm",
        ".ccm",
    }
    native_root = native.resolve()
    public_modules = _discover_public_modules(public)
    for source in sorted(p for p in native.rglob("*") if p.suffix in extensions):
        rel_path = source.resolve().relative_to(native_root).as_posix()
        file_allowed = ALLOWED_FILE_SYSTEM_HEADERS.get(rel_path, frozenset())
        is_interface = source.suffix in INTERFACE_EXTENSIONS
        text = source.read_text(encoding="utf-8")
        stripped = strip_cpp_comments_for_directives(text)
        for number, line in enumerate(stripped.splitlines(), 1):
            imp = IMPORT_DIRECTIVE.match(line)
            if imp:
                target = imp.group(1)
                if not _is_allowed_module_import(target, public_modules):
                    errors.append(f"{source}:{number}: forbidden or unknown module import {target!r}")
                continue
            directive = DIRECTIVE.match(line)
            if not directive:
                continue
            literal = LITERAL.match(directive.group(1))
            if not literal or (literal[1], literal[3]) not in {("<", ">"), ('"', '"')}:
                errors.append(f"{source}:{number}: include must name a literal header")
                continue
            delimiter, name = literal[1], literal[2]
            parts = PurePosixPath(name).parts
            safe = (
                bool(parts)
                and "\\" not in name
                and ":" not in name
                and not name.startswith("/")
                and all(p not in {".", ".."} for p in parts)
            )
            allowed = False
            if safe and delimiter == "<":
                if name in PLATFORM_HEADERS and is_interface:
                    kind = "module interface" if source.suffix in MODULE_INTERFACE_EXTENSIONS else "header"
                    errors.append(f"{source}:{number}: platform header {name!r} must not be included from a {kind}")
                    continue
                allowed = (
                    (name in SYSTEM_HEADERS and name not in FORBIDDEN_STL_HEADERS)
                    or (name in PLATFORM_HEADERS and not is_interface)
                    or name in ALLOWED_LOIA_MACRO_HEADERS
                    or name in file_allowed
                )
            if not allowed:
                errors.append(f"{source}:{number}: forbidden or unknown include {name!r}")
    return errors
