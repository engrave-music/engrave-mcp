"""Shared native includes helpers."""

from __future__ import annotations

import re
from pathlib import Path, PurePosixPath

DIRECTIVE = re.compile(r"^\s*#\s*include\b(.*)$")


LITERAL = re.compile(r'^\s*([<"])([^">]+)([">])')


# STL headers banned in host code in favor of @loia and <engrave/fs.h>.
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
ALLOWED_FILE_SYSTEM_HEADERS: dict[str, frozenset[str]] = {
    "tests/host_api_test_support.h": frozenset({"ostream"}),
}

# Standard C headers and minimal compiler-magic language-support headers allowed in host code.
SYSTEM_HEADERS = frozenset(
    [
        "assert.h",
        "errno.h",
        "fenv.h",
        "float.h",
        "initializer_list",
        "inttypes.h",
        "limits.h",
        "signal.h",
        "stdarg.h",
        "stddef.h",
        "stdint.h",
        "stdio.h",
        "stdlib.h",
        "string.h",
        "time.h",
    ]
)

# OS/platform headers: allowed only in implementation (.c/.cpp) files, never in headers.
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

assert SYSTEM_HEADERS.isdisjoint(FORBIDDEN_STL_HEADERS)
assert PLATFORM_HEADERS.isdisjoint(FORBIDDEN_STL_HEADERS)
assert PLATFORM_HEADERS.isdisjoint(SYSTEM_HEADERS)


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
    }
    native_root = native.resolve()
    for source in sorted(p for p in native.rglob("*") if p.suffix in extensions):
        rel_path = source.resolve().relative_to(native_root).as_posix()
        file_allowed = ALLOWED_FILE_SYSTEM_HEADERS.get(rel_path, frozenset())
        for number, line in enumerate(source.read_text(encoding="utf-8").splitlines(), 1):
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
            if safe and name.startswith("engrave/"):
                candidate = (public / name).resolve()
                allowed = (
                    name != "engrave/fs_win32.h" and candidate.is_relative_to(public.resolve()) and candidate.is_file()
                )
            elif safe and delimiter == '"':
                candidate = (native / name).resolve()
                allowed = candidate.is_relative_to(native_root) and candidate.is_file()
            elif safe:
                is_header = source.suffix in HEADER_EXTENSIONS
                if name in PLATFORM_HEADERS and is_header:
                    errors.append(f"{source}:{number}: platform header {name!r} must not be included from a header")
                    continue
                allowed = (
                    (name in SYSTEM_HEADERS and name not in FORBIDDEN_STL_HEADERS)
                    or (name in PLATFORM_HEADERS and not is_header)
                    or name in file_allowed
                    or name.startswith("loia/")
                    or name.startswith("gtest/")
                )
            if not allowed:
                errors.append(f"{source}:{number}: forbidden or unknown include {name!r}")
    return errors
