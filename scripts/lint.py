#!/usr/bin/env python3
"""Run linters (ruff for Python, clice or clang-tidy for C++) on project files.

The C++ linter runs one process per translation unit, on as many threads as
there are jobs: clang-tidy parses one file at a time, so a single process over
a whole tree leaves every core but one idle. Translation units the database
lists for several targets are checked once: references are resolved against a
temporary database carrying the selected entries only, because clang-tidy
re-parses a file once per entry of the database it is given.
"""

from __future__ import annotations

import argparse
import json
import os
import shlex
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from _clice_common import (
    clice_project_root,
    clice_suppression_pattern,
    find_clice,
    project_files,
    scoped_clice_lint_config,
    should_ignore,
    text_uses_cpp_modules,
    worker_count,
)
from engine_style import ENGINE_ROOT

MODULE_INTERFACE_EXTENSIONS = {".cppm", ".ixx", ".ccm"}
CPP_EXTENSIONS = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".cppm", ".ixx", ".ccm"}
HEADER_EXTENSIONS = {".h", ".hh", ".hpp", ".hxx"}
PYTHON_EXTENSIONS = {".py", ".pyi"}
# Translation units excluded from the host build on Windows (`target_compatible_with = ["@platforms//os:linux"]`).
WINDOWS_INCOMPATIBLE_SOURCES = {"engrave_mcp/tests/publication_test.cpp"}

BACKENDS = ("auto", "clice", "clang-tidy")

# Flags that only name the object/BMI file's place. Two database entries for one
# file that differ in these compile the same source the same way.
SEPARATE_OUTPUT_FLAGS = {
    "-o",
    "-MF",
    "-MT",
    "-MQ",
    "-Fd",
    "/Fo",
    "/Fd",
    "--output",
    "-fmodule-output",
    "-fmodule-file",
    "-fprebuilt-module-path",
}
ATTACHED_OUTPUT_PREFIXES = (
    "/Fo",
    "/Fd",
    "-MF",
    "-MT",
    "-MQ",
    "-Fd",
    "-fmodule-output=",
    "-fmodule-file=",
    "-fprebuilt-module-path=",
)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Run linters on tracked project files.")
    parser.add_argument(
        "paths",
        nargs="*",
        type=Path,
        default=[Path(".")],
        help="files or directories to lint (defaults to current directory)",
    )
    parser.add_argument(
        "--fix",
        action="store_true",
        help="automatically apply lint fixes where available",
    )
    parser.add_argument(
        "--backend",
        choices=BACKENDS,
        default="auto",
        help=(
            "'auto' uses scoped clice 1.2+ for modular C++23 units and parallel clang-tidy for non-modular "
            "files or --fix; explicit 'clice' checks every translation unit in the compilation database (or "
            "the requested DB units); 'clang-tidy' forces clang-tidy (default: auto)"
        ),
    )
    parser.add_argument("--engine-root", type=Path, default=ENGINE_ROOT, help="engine checkout (with --engine)")
    parser.add_argument("--engine", action="store_true", help="check compiled owned engine translation units")
    parser.add_argument(
        "-j",
        "--jobs",
        type=int,
        default=max(1, os.cpu_count() or 1),
        help="lint processes to run at once (default: CPU count)",
    )
    parser.add_argument("-q", "--quiet", action="store_true", help="suppress progress messages when checks pass")
    parser.add_argument(
        "--changed",
        nargs="?",
        const="origin/main",
        metavar="BASE",
        help="lint host files changed since the merge base with BASE (default: origin/main)",
    )
    args = parser.parse_args()
    if args.changed and args.engine:
        parser.error("--changed selects files in the host checkout")
    return args


def changed_files(repo_root: Path, base: str, paths: list[Path]) -> list[Path]:
    # Include staged and working-tree edits as well as committed branch changes.
    output = subprocess.check_output(
        [
            "git",
            "diff",
            "--no-relative",
            "--name-only",
            "-z",
            "--diff-filter=ACMRT",
            "--merge-base",
            "--end-of-options",
            base,
            "--",
            *map(str, paths),
        ]
    )
    files = [Path(os.fsdecode(name)) for name in output.split(b"\0") if name]
    return [repo_root / path for path in files if not should_ignore(path) and (repo_root / path).is_file()]


def covers_project(paths: list[Path], repo_root: Path) -> bool:
    """Whether the request is the whole project, which is all clice lint checks."""
    for path in paths:
        try:
            if path.resolve() != repo_root.resolve():
                return False
        except OSError:
            return False
    return True


def resolve_backend(args: argparse.Namespace, repo_root: Path) -> tuple[str, Path | None, Path | None]:
    """Pick the C++ linter: the backend, its binary and clice's project root."""
    if args.fix:
        if args.backend == "clice":
            print("lint: --fix needs clang-tidy's fix mode; using clang-tidy", file=sys.stderr)
        return "clang-tidy", None, None
    if args.backend == "clang-tidy":
        return "clang-tidy", None, None

    binary = find_clice("lint")
    workspace = clice_project_root(repo_root)
    if binary is None or workspace is None:
        if args.backend == "clice":
            print("lint: no clice binary (CLICE_BIN or PATH) or no clice.toml; using clang-tidy", file=sys.stderr)
        return "clang-tidy", None, None
    # Explicit --backend clice runs full-database or strict-DB clice lint here.
    # For --backend auto, lint_cpp() routes modular C++23 translation units to
    # scoped clice 1.2+ (has_modular_units) and falls back to clang-tidy only
    # for non-modular files or --fix.
    if args.backend == "auto":
        return "clang-tidy", None, None
    return "clice", binary, workspace


def find_compile_commands(repo_root: Path) -> Path:
    """Return the freshest compilation database, generating one only if none exists."""
    candidates = [
        repo_root / "build/release/compile_commands.json",
        repo_root / "build/dist/compile_commands.json",
        repo_root / "build/debug/compile_commands.json",
        repo_root / "build/releasedbg/compile_commands.json",
        repo_root / "build/asan/compile_commands.json",
        repo_root / "build/tsan/compile_commands.json",
        repo_root / "compile_commands.json",
    ]
    existing = [path for path in candidates if path.is_file()]
    if existing:
        return max(existing, key=lambda path: path.stat().st_mtime_ns)
    print("compile_commands.json not found; generating via scripts/bbuild.py compdb...", flush=True)
    fallback = repo_root / "build/release/compile_commands.json"
    try:
        subprocess.check_call([sys.executable, str(repo_root / "scripts/bbuild.py"), "compdb"], cwd=repo_root)
    except (OSError, subprocess.CalledProcessError) as error:
        raise ValueError(f"cannot generate compile_commands.json: {error}") from error
    return fallback


def compile_database(repo_root: Path) -> tuple[Path, list[dict]]:
    database_path = find_compile_commands(repo_root)
    return database_path, json.loads(database_path.read_text(encoding="utf-8"))


def entry_path(entry: dict) -> Path:
    path = Path(entry["file"])
    if not path.is_absolute():
        path = Path(entry["directory"]) / path
    return path.resolve()


def entry_directory(entry: dict) -> str:
    directory = entry.get("directory")
    if not directory:
        return ""
    return str(Path(directory).resolve()).replace("\\", "/")


def normalized_arguments(entry: dict) -> tuple[str, ...]:
    """The compile command with the flags that only name output files removed."""
    arguments = entry.get("arguments")
    if arguments is None:
        arguments = shlex.split(entry.get("command", ""), posix=False)
    source = str(entry["file"]).replace("\\", "/")
    normalized = []
    skip = False
    for argument in arguments:
        if skip:
            skip = False
            continue
        cooked = argument.replace("\\", "/")
        if cooked in SEPARATE_OUTPUT_FLAGS:
            skip = True
            continue
        if cooked.startswith(ATTACHED_OUTPUT_PREFIXES):
            continue
        if cooked == source:
            continue
        normalized.append(cooked)
    return tuple(normalized)


def selected_units(database: list[dict], requested: set[Path]) -> tuple[list[dict], int, int]:
    """Keep one entry per distinct (source, directory, normalized command) tuple.

    Identical duplicates across targets are collapsed, while distinct
    compile configurations (e.g. test hooks enabled vs production or differing
    working directories) are retained so clang-tidy checks every variant. Header
    entries are dropped, as headers are checked through the translation units
    including them (`HeaderFilterRegex`).
    """
    entries = []
    seen_commands: dict[Path, set[tuple[str, tuple[str, ...]]]] = {}
    duplicates = 0
    variants = 0
    for entry in database:
        path = entry_path(entry)
        if path.suffix.lower() in HEADER_EXTENSIONS or path not in requested:
            continue
        command = (entry_directory(entry), normalized_arguments(entry))
        commands = seen_commands.setdefault(path, set())
        if command in commands:
            duplicates += 1
            continue
        if commands:
            variants += 1
        commands.add(command)
        entries.append(entry)
    return entries, duplicates, variants


def entry_arguments(entry: dict) -> list[str]:
    arguments = entry.get("arguments")
    if arguments is None:
        return shlex.split(entry.get("command", ""), posix=False)
    return list(arguments)


def is_module_interface_entry(entry: dict) -> bool:
    if entry_path(entry).suffix.lower() in MODULE_INTERFACE_EXTENSIONS:
        return True
    args = entry_arguments(entry)
    for idx, tok in enumerate(args):
        if tok == "-x" and idx + 1 < len(args) and args[idx + 1] == "c++-module":
            return True
    return False


def source_uses_modules(path: Path) -> bool:
    if path.suffix.lower() in MODULE_INTERFACE_EXTENSIONS:
        return True
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return False
    return text_uses_cpp_modules(text)


def has_modular_units(units: list[dict], extra_paths: list[Path]) -> bool:
    for entry in units:
        if is_module_interface_entry(entry) or source_uses_modules(entry_path(entry)):
            return True
    return any(source_uses_modules(path) for path in extra_paths)


def run_scoped_clice_lint(
    binary: Path,
    workspace: Path,
    database: list[dict],
    units: list[dict],
    jobs: int,
    *,
    quiet: bool = False,
) -> int:
    """Run `clice lint` scoped to `units` while supplying all module interfaces from `database`."""
    selected_paths = {entry_path(entry) for entry in units}
    scoped_entries: list[dict] = list(units)
    seen: set[tuple[Path, str, tuple[str, ...]]] = {
        (entry_path(entry), entry_directory(entry), normalized_arguments(entry)) for entry in units
    }
    suppressed_patterns: set[str] = set()
    ws_resolved = workspace.resolve()

    for entry in database:
        if not is_module_interface_entry(entry):
            continue
        path = entry_path(entry)
        key = (path, entry_directory(entry), normalized_arguments(entry))
        if key not in seen:
            seen.add(key)
            scoped_entries.append(entry)
        if path not in selected_paths:
            suppressed_patterns.add(clice_suppression_pattern(path, ws_resolved))

    if not quiet:
        print(
            f"Running scoped clice lint on {len(selected_paths)} modular file(s) "
            f"({len(scoped_entries)} database entries incl. module providers) with {worker_count(jobs)} job(s)...",
            flush=True,
        )

    with tempfile.TemporaryDirectory(prefix="engrave-clice-lint-") as tmp_dir:
        tmp_path = Path(tmp_dir)
        (tmp_path / "compile_commands.json").write_text(json.dumps(scoped_entries), encoding="utf-8")
        try:
            with scoped_clice_lint_config(ws_resolved, tmp_path, suppressed_patterns) as cfg_tag:
                result = subprocess.run(
                    [
                        str(binary),
                        "lint",
                        "--workspace",
                        str(ws_resolved),
                        "--configuration",
                        cfg_tag,
                        "--jobs",
                        str(worker_count(jobs)),
                    ],
                    capture_output=True,
                    text=True,
                    errors="replace",
                )
        except OSError as error:
            print(f"lint: failed to run {binary} ({error})", file=sys.stderr)
            return 2

    if result.stdout:
        print(result.stdout, end="", flush=True)
    if result.stderr:
        print(result.stderr, end="", file=sys.stderr, flush=True)
    return result.returncode


def run_clang_tidy(
    args: argparse.Namespace,
    repo_root: Path,
    cpp_files: list[Path],
    *,
    database_info: tuple[Path, list[dict]] | None = None,
) -> int:
    if database_info is None:
        try:
            database_path, database = compile_database(repo_root)
        except (OSError, ValueError) as error:
            print(f"lint: {error}", file=sys.stderr)
            return 1
    else:
        database_path, database = database_info

    requested = {path.resolve() for path in cpp_files}
    explicit_files = {path.resolve() for path in args.paths if path.is_file()}
    units, duplicates, variants = selected_units(database, requested)
    known = {entry_path(entry) for entry in units}
    # Headers without a database entry are checked through the translation
    # units that include them (`HeaderFilterRegex`), unless named explicitly.
    extra = sorted(
        path
        for path in requested
        if path not in known
        and (path.suffix.lower() not in HEADER_EXTENSIONS or path in explicit_files)
        and not (
            os.name == "nt"
            and path not in explicit_files
            and path.relative_to(repo_root.resolve()).as_posix() in WINDOWS_INCOMPATIBLE_SOURCES
        )
    )
    jobs = sorted(known)
    jobs += extra

    workers = worker_count(args.jobs)
    if args.fix:
        # A header several units include would be edited from those units at
        # once; one process at a time keeps the fixes additive.
        workers = 1
        print("lint: --fix runs clang-tidy one file at a time", file=sys.stderr)

    if not args.quiet:
        print(
            f"Running clang-tidy on {len(jobs)} file(s) from {len(units)} translation unit entry/entries "
            f"({duplicates} duplicate collapsed, {variants} distinct variant(s) retained) with {workers} job(s)...",
            flush=True,
        )

    # clang-tidy re-parses a file once per database entry naming it, so the
    # selected entries are handed over as a database of their own. Every entry
    # carries an absolute working directory, which keeps it valid away from the
    # project root, and header lookups keep the units that hold them.
    package = database_path.parent
    temporary = None
    if units and len(units) != len(database):
        try:
            temporary = tempfile.TemporaryDirectory(prefix="engrave-lint-")
            (Path(temporary.name) / "compile_commands.json").write_text(json.dumps(units), encoding="utf-8")
            package = Path(temporary.name)
        except OSError as error:
            print(f"lint: cannot stage the collapsed database ({error}); linting {database_path}", file=sys.stderr)
            if temporary is not None:
                temporary.cleanup()
                temporary = None

    command = ["clang-tidy", "--quiet", "-p", str(package)]
    if args.fix:
        command += ["--fix-errors", "--format-style=file"]

    def check(path: Path):
        result = subprocess.run([*command, str(path)], capture_output=True, text=True, errors="replace")
        return path, result.returncode, result.stdout, result.stderr

    try:
        with ThreadPoolExecutor(max_workers=workers) as pool:
            outcomes = list(pool.map(check, jobs))
    finally:
        if temporary is not None:
            temporary.cleanup()

    returncode = 0
    failed = 0
    for path, code, stdout, stderr in outcomes:
        if code != 0 or stdout.strip():
            print(f"{path}: exit {code}", flush=True)
            if stdout:
                print(stdout, end="", flush=True)
            if stderr:
                print(stderr, end="", file=sys.stderr, flush=True)
        if code != 0:
            failed += 1
            if returncode == 0:
                returncode = code
    if not args.quiet or failed:
        print(f"Checked {len(outcomes)} C++ file(s), {failed} failed.", flush=True)
    return returncode


def lint_clice(binary: Path, workspace: Path, jobs: int) -> int:
    try:
        result = subprocess.run(
            [str(binary), "lint", "--workspace", str(workspace), "--jobs", str(worker_count(jobs))],
            capture_output=True,
            text=True,
            errors="replace",
        )
    except OSError as error:
        print(f"lint: failed to run {binary} ({error})", file=sys.stderr)
        return 2
    if result.stdout:
        print(result.stdout, end="", flush=True)
    if result.stderr:
        print(result.stderr, end="", file=sys.stderr, flush=True)
    return result.returncode


def lint_cpp(args: argparse.Namespace, repo_root: Path, cpp_files: list[Path]) -> int:
    try:
        database_path, database = compile_database(repo_root)
    except (OSError, ValueError) as error:
        print(f"lint: {error}", file=sys.stderr)
        return 1

    requested = {path.resolve() for path in cpp_files}
    explicit_files = {path.resolve() for path in args.paths if path.is_file()}
    units, _, _ = selected_units(database, requested)
    known = {entry_path(entry) for entry in units}
    extra = sorted(
        path
        for path in requested
        if path not in known
        and (path.suffix.lower() not in HEADER_EXTENSIONS or path in explicit_files)
        and not (
            os.name == "nt"
            and path not in explicit_files
            and path.relative_to(repo_root.resolve()).as_posix() in WINDOWS_INCOMPATIBLE_SOURCES
        )
    )

    backend, binary, workspace = resolve_backend(args, repo_root)
    if backend == "clice" and binary is not None and workspace is not None:
        if covers_project(args.paths, repo_root):
            returncode = lint_clice(binary, workspace, args.jobs)
            if returncode != 2:
                return returncode
            print("lint: clice lint could not run here; using clang-tidy", file=sys.stderr)
        else:
            if extra:
                names = ", ".join(str(path) for path in extra)
                print(f"lint: requested file(s) missing from compile_commands.json: {names}", file=sys.stderr)
                return 1
            if not units:
                print("lint: no compiled C++ translation units selected", file=sys.stderr)
                return 1
            returncode = run_scoped_clice_lint(binary, workspace, database, units, args.jobs, quiet=args.quiet)
            if returncode != 2:
                return returncode
            print("lint: clice lint could not run here; using clang-tidy", file=sys.stderr)

    if args.backend == "auto" and has_modular_units(units, extra):
        if args.fix:
            print(
                "lint: --fix is not supported for C++23 module units (clang-tidy cannot parse modules without a module builder)",
                file=sys.stderr,
            )
            return 1
        clice_bin = find_clice("lint")
        clice_ws = clice_project_root(repo_root)
        if clice_bin is None or clice_ws is None:
            print(
                "lint: selected files use C++23 modules, which clang-tidy cannot parse without a module builder; "
                "install clice 1.2+ (or set CLICE_BIN) with a workspace clice.toml to lint modular translation units",
                file=sys.stderr,
            )
            return 1
        missing_modular = [path for path in extra if source_uses_modules(path)]
        if missing_modular:
            names = ", ".join(str(path) for path in missing_modular)
            print(
                f"lint: modular file(s) missing from compile_commands.json ({names}); run `pixi run compdb`",
                file=sys.stderr,
            )
            return 1
        rc = 0
        if units:
            rc = run_scoped_clice_lint(clice_bin, clice_ws, database, units, args.jobs, quiet=args.quiet)
        extra_non_modular = [path for path in extra if path not in missing_modular]
        if extra_non_modular:
            extra_rc = run_clang_tidy(args, repo_root, extra_non_modular, database_info=(database_path, database))
            if rc == 0:
                rc = extra_rc
        return rc

    return run_clang_tidy(args, repo_root, cpp_files, database_info=(database_path, database))


def main() -> int:
    args = parse_args()
    if args.engine:
        script = args.engine_root / "tools/lint.py"
        if not script.is_file():
            print(f"lint: {script} is missing; is the engine submodule initialized?", file=sys.stderr)
            return 1
        return subprocess.call([sys.executable, str(script), *sys.argv[1:]])
    repo_root = Path(subprocess.check_output(["git", "rev-parse", "--show-toplevel"], text=True).strip())

    try:
        if args.changed:
            files = changed_files(repo_root, args.changed, args.paths)
            # Backends use args.paths to distinguish an explicit selection from a full database lint.
            args.paths = files
        else:
            files = project_files(args.paths)
    except (ValueError, FileNotFoundError, subprocess.CalledProcessError) as error:
        print(f"lint: {error}", file=sys.stderr)
        return 1

    py_files = [f for f in files if f.suffix.lower() in PYTHON_EXTENSIONS]
    cpp_files = [f for f in files if f.suffix.lower() in CPP_EXTENSIONS]

    total_returncode = 0

    if py_files:
        if not args.quiet:
            print(f"Running ruff check on {len(py_files)} Python file(s)...", flush=True)
        command = ["ruff", "check"]
        if args.quiet:
            command.append("--quiet")
        if args.fix:
            command.append("--fix")
        command.extend(map(str, py_files))
        returncode = subprocess.run(command, cwd=repo_root, check=False).returncode
        if returncode != 0:
            total_returncode = returncode

    if cpp_files:
        returncode = lint_cpp(args, repo_root, cpp_files)
        if returncode != 0:
            total_returncode = returncode

    rules_script = repo_root / "scripts/check_repo_rules.py"
    if rules_script.is_file():
        rules_cmd = [sys.executable, str(rules_script)]
        rules_result = subprocess.run(rules_cmd, cwd=repo_root, capture_output=args.quiet, text=True, check=False)
        if rules_result.returncode != 0:
            if args.quiet and rules_result.stderr:
                print(rules_result.stderr, end="", file=sys.stderr, flush=True)
            total_returncode = rules_result.returncode

    return total_returncode


if __name__ == "__main__":
    sys.exit(main())
