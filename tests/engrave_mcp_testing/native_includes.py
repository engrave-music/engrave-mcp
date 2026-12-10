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

# Standard C headers allowed in host code (stdint.h, stddef.h, inttypes.h,
# limits.h, and float.h are banned in favor of <loia/types.h> and <loia/limits.h>).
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
MODULE_INTERFACE_EXTENSIONS = frozenset({".cppm", ".ixx", ".ccm"})
INTERFACE_EXTENSIONS = HEADER_EXTENSIONS | MODULE_INTERFACE_EXTENSIONS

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
        ".ccm",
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
                is_interface = source.suffix in INTERFACE_EXTENSIONS
                if name in PLATFORM_HEADERS and is_interface:
                    kind = "module interface" if source.suffix in MODULE_INTERFACE_EXTENSIONS else "header"
                    errors.append(f"{source}:{number}: platform header {name!r} must not be included from a {kind}")
                    continue
                allowed = (
                    (name in SYSTEM_HEADERS and name not in FORBIDDEN_STL_HEADERS)
                    or (name in PLATFORM_HEADERS and not is_interface)
                    or name in file_allowed
                    or name.startswith("loia/")
                    or name.startswith("gtest/")
                )
            if not allowed:
                errors.append(f"{source}:{number}: forbidden or unknown include {name!r}")
    return errors
