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
        "array",
        "atomic",
        "barrier",
        "bit",
        "bitset",
        "cctype",
        "cfloat",
        "charconv",
        "chrono",
        "climits",
        "cmath",
        "compare",
        "concepts",
        "condition_variable",
        "cstddef",
        "cstdint",
        "cstdio",
        "cstring",
        "deque",
        "expected",
        "filesystem",
        "format",
        "forward_list",
        "fstream",
        "functional",
        "future",
        "iostream",
        "istream",
        "iterator",
        "latch",
        "limits",
        "list",
        "map",
        "memory",
        "mutex",
        "numeric",
        "optional",
        "ostream",
        "print",
        "queue",
        "random",
        "ranges",
        "regex",
        "semaphore",
        "set",
        "shared_mutex",
        "span",
        "sstream",
        "stack",
        "stop_token",
        "string",
        "string_view",
        "system_error",
        "thread",
        "tuple",
        "type_traits",
        "typeinfo",
        "unordered_map",
        "unordered_set",
        "utility",
        "variant",
        "vector",
    }
)

# Minimal per-file allowlist for genuine STL boundary bridges (relative POSIX path under native root).
ALLOWED_FILE_SYSTEM_HEADERS: dict[str, frozenset[str]] = {
    "tests/host_api_test_support.h": frozenset({"ostream"}),
}

SYSTEM_HEADERS = frozenset(
    [
        "any",
        "cassert",
        "cerrno",
        "cfenv",
        "cinttypes",
        "ciso646",
        "clocale",
        "codecvt",
        "complex",
        "coroutine",
        "csetjmp",
        "csignal",
        "cstdarg",
        "cstdlib",
        "ctgmath",
        "ctime",
        "cuchar",
        "cwchar",
        "cwctype",
        "exception",
        "execution",
        "initializer_list",
        "iomanip",
        "ios",
        "iosfwd",
        "locale",
        "mdspan",
        "memory_resource",
        "new",
        "numbers",
        "ratio",
        "scoped_allocator",
        "source_location",
        "spanstream",
        "stacktrace",
        "stdexcept",
        "stdfloat",
        "streambuf",
        "strstream",
        "syncstream",
        "typeindex",
        "valarray",
        "version",
        "Windows.h",
        "windows.h",
        "fcntl.h",
        "io.h",
        "poll.h",
        "signal.h",
        "spawn.h",
        "unistd.h",
        "sys/prctl.h",
        "sys/wait.h",
        "sys/stat.h",
        "aclapi.h",
        "sddl.h",
    ]
)

assert SYSTEM_HEADERS.isdisjoint(FORBIDDEN_STL_HEADERS)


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
                allowed = (
                    (name in SYSTEM_HEADERS and name not in FORBIDDEN_STL_HEADERS)
                    or name in file_allowed
                    or name == "asio.hpp"
                    or name.startswith("asio/")
                    or name.startswith("loia/")
                    or name.startswith("gtest/")
                )
            if not allowed:
                errors.append(f"{source}:{number}: forbidden or unknown include {name!r}")
    return errors
