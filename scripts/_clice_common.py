"""Shared git file discovery and clice configuration helpers for format.py and lint.py."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from collections.abc import Collection, Sequence
from pathlib import Path

IGNORED_PREFIXES = (
    "vendor/",
    ".upstream/",
    "tests/data/",
    ".pixi/",
    "build/",
    ".runtime/",
)


def should_ignore(path: Path, ignored_filenames: Collection[str] = ()) -> bool:
    posix_path = path.as_posix()
    if any(posix_path.startswith(prefix) for prefix in IGNORED_PREFIXES):
        return True
    if ignored_filenames and path.name in ignored_filenames:
        return True
    return False


def project_files(paths: list[Path], *, ignored_filenames: Collection[str] = ()) -> list[Path]:
    for path in paths:
        if not path.exists():
            raise FileNotFoundError(path)
    command = [
        "git",
        "ls-files",
        "-z",
        "--cached",
        "--others",
        "--exclude-standard",
        "--",
        *map(str, paths),
    ]

    output = subprocess.check_output(command)
    files = [Path(path.decode()) for path in output.split(b"\0") if path]
    return [path for path in files if path.is_file() and not should_ignore(path, ignored_filenames)]


def is_within(path: Path, root: Path) -> bool:
    try:
        path.resolve().relative_to(root.resolve())
    except ValueError:
        return False
    return True


def clice_project_root(target: Path | Sequence[Path]) -> Path | None:
    """The nearest directory at or above a path or file list that holds clice's config."""
    if isinstance(target, Path):
        start = target.resolve()
    else:
        if not target:
            return None
        start = Path(target[0]).resolve()
    directories = (start, *start.parents) if start.is_dir() else start.parents
    for directory in directories:
        if (directory / "clice.toml").is_file() or (directory / ".clice" / "config.toml").is_file():
            return directory
    return None


def find_clice(tool_name: str = "clice") -> Path | None:
    """A standalone clice: CLICE_BIN, else PATH. clice.toml needs clice 1.0+,
    newer than the servers editor extensions bundle, so those are not searched."""
    configured = os.environ.get("CLICE_BIN")
    if configured:
        binary = Path(configured).expanduser()
        if binary.is_file():
            return binary
        print(f"{tool_name}: CLICE_BIN={configured} is not a file", file=sys.stderr)
    on_path = shutil.which("clice")
    return Path(on_path) if on_path else None


def declared_databases(workspace: Path) -> list[Path] | None:
    """The compilation databases the active clice configuration declares.

    `None` means the configuration cannot be read here, leaving clice itself
    to decide whether it can run.
    """
    config = workspace / "clice.toml"
    if not config.is_file():
        config = workspace / ".clice" / "config.toml"
    try:
        import tomllib
    except ImportError:  # pragma: no cover - Python earlier than 3.11
        return None
    try:
        settings = tomllib.loads(config.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None

    default = settings.get("default_configuration") or ""
    rules = [rule for rule in settings.get("rules", []) if isinstance(rule, dict)]
    tags = [rule["configuration"] for rule in rules if rule.get("configuration")]
    if not default and tags:
        # clice falls back to the first declared tag.
        default = tags[0]
    entries: list[str] = []
    for rule in rules:
        tag = rule.get("configuration") or ""
        if tag and tag != default:
            continue
        entries += [entry for entry in rule.get("compile_commands", []) if isinstance(entry, str)]
    if not entries:
        entries = ["compile_commands.json"]

    resolved = []
    for entry in entries:
        path = Path(entry.replace("${workspace}", str(workspace)))
        if not path.is_absolute():
            path = workspace / path
        resolved.append(path if path.suffix.lower() == ".json" else path / "compile_commands.json")
    return resolved


def clice_database(workspace: Path) -> Path | None:
    """A compilation database clice loads for its active configuration."""
    databases = declared_databases(workspace)
    if databases is None:
        return None
    for database in databases:
        if database.is_file():
            return database
    for database in (workspace / "compile_commands.json", *workspace.glob("*/compile_commands.json")):
        if database.is_file():
            return database
    return None


def worker_count(jobs: int) -> int:
    """Processes to run at once; a non-positive count means the CPU count."""
    return jobs if jobs > 0 else max(1, os.cpu_count() or 1)
