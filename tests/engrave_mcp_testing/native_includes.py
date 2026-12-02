"""Shared native includes helpers."""

from __future__ import annotations

import re
from pathlib import Path, PurePosixPath

DIRECTIVE = re.compile(r"^\s*#\s*include\b(.*)$")


LITERAL = re.compile(r'^\s*([<"])([^">]+)([">])')


# STL headers banned in host code in favor of @loia, @unordered_dense, and <engrave/fs.h>.
FORBIDDEN_STL_HEADERS = frozenset(
    {
        "chrono",
        "condition_variable",
        "expected",
        "filesystem",
        "format",
        "functional",
        "iostream",
        "map",
        "mutex",
        "optional",
        "set",
        "sstream",
        "string_view",
        "thread",
        "unordered_map",
        "unordered_set",
        "vector",
    }
)

# Minimal per-file allowlist for genuine STL boundary bridges (relative POSIX path under native root).
ALLOWED_FILE_SYSTEM_HEADERS: dict[str, frozenset[str]] = {}

SYSTEM_HEADERS = frozenset(
    [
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
        "cinttypes",
        "ciso646",
        "climits",
        "clocale",
        "cmath",
        "codecvt",
        "compare",
        "complex",
        "concepts",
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
        "forward_list",
        "fstream",
        "future",
        "generator",
        "initializer_list",
        "iomanip",
        "ios",
        "iosfwd",
        "istream",
        "iterator",
        "latch",
        "limits",
        "list",
        "locale",
        "mdspan",
        "memory",
        "memory_resource",
        "new",
        "numbers",
        "numeric",
        "ostream",
        "print",
        "queue",
        "random",
        "ranges",
        "ratio",
        "regex",
        "scoped_allocator",
        "semaphore",
        "shared_mutex",
        "source_location",
        "span",
        "spanstream",
        "stack",
        "stacktrace",
        "stdexcept",
        "stdfloat",
        "stop_token",
        "streambuf",
        "string",
        "strstream",
        "syncstream",
        "system_error",
        "tuple",
        "typeindex",
        "typeinfo",
        "type_traits",
        "utility",
        "valarray",
        "variant",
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
                allowed = candidate.is_relative_to(public.resolve()) and candidate.is_file()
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
                    or name.startswith("gtl/")
                    or name.startswith("dyn/")
                    or name.startswith("ankerl/")
                    or name.startswith("amc/")
                )
            if not allowed:
                errors.append(f"{source}:{number}: forbidden or unknown include {name!r}")
    return errors
