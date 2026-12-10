"""Shared git file discovery and clice configuration helpers for format.py and lint.py."""

from __future__ import annotations

import contextlib
import json
import os
import re
import secrets
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from collections.abc import Collection, Iterator, Sequence
from pathlib import Path

_SCOPED_LINT_BEGIN_PREFIX = b"# BEGIN ENGRAVE_SCOPED_LINT "
_SCOPED_LINT_STALE_RE = re.compile(
    rb"(\n)?# BEGIN ENGRAVE_SCOPED_LINT [^\r\n]*?( \[SEP\])?\r?\n[\s\S]*?# END ENGRAVE_SCOPED_LINT [^\r\n]*\r?\n?"
)

_CPP_MODULE_DIRECTIVE_RE = re.compile(
    r"^\s*(?:export\s+)?(?:module\s*(?:;|[A-Za-z_][\w.:]*\s*;)"
    r'|import\s+(?:[A-Za-z_][\w.:]*|:[A-Za-z_][\w.]*|<[^>]+>|"[^"]+")\s*;)',
    re.MULTILINE,
)


def strip_cpp_comments_and_strings(text: str) -> str:
    """Replace C++ comments and string/char literals with spaces while preserving newlines."""
    out: list[str] = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""

        if ch == "/" and nxt == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
            continue

        if ch == "/" and nxt == "*":
            out.append("  ")
            i += 2
            while i < n:
                if text[i] == "*" and i + 1 < n and text[i + 1] == "/":
                    out.append("  ")
                    i += 2
                    break
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
            continue

        raw_start = None
        if ch == "R" and nxt == '"':
            raw_start = i + 2
        elif ch in ("u", "U", "L"):
            if text[i : i + 3] in ('uR"', 'UR"', 'LR"'):
                raw_start = i + 3
            elif text[i : i + 4] == 'u8R"':
                raw_start = i + 4
        if raw_start is not None:
            paren = text.find("(", raw_start)
            if paren != -1 and "\n" not in text[raw_start:paren] and paren - raw_start <= 16:
                delim = text[raw_start:paren]
                end_seq = f'){delim}"'
                end_idx = text.find(end_seq, paren + 1)
                if end_idx != -1:
                    end_pos = end_idx + len(end_seq)
                    for c in text[i:end_pos]:
                        out.append("\n" if c == "\n" else " ")
                    i = end_pos
                    continue

        if ch == '"':
            out.append(" ")
            i += 1
            while i < n:
                c = text[i]
                if c == "\\" and i + 1 < n:
                    out.append("\n" if text[i + 1] == "\n" else " ")
                    i += 2
                    continue
                out.append("\n" if c == "\n" else " ")
                i += 1
                if c == '"':
                    break
            continue

        if ch == "'":
            prev = text[i - 1] if i > 0 else ""
            if prev.isalnum() or prev == "_":
                out.append(ch)
                i += 1
                continue
            out.append(" ")
            i += 1
            while i < n:
                c = text[i]
                if c == "\\" and i + 1 < n:
                    out.append(" ")
                    i += 2
                    continue
                out.append("\n" if c == "\n" else " ")
                i += 1
                if c == "'":
                    break
            continue

        out.append(ch)
        i += 1
    return "".join(out)


def text_uses_cpp_modules(text: str) -> bool:
    """Return True if C++ source text contains a module or import directive outside comments/strings."""
    return bool(_CPP_MODULE_DIRECTIVE_RE.search(strip_cpp_comments_and_strings(text)))


def clice_suppression_pattern(path: Path, workspace: Path) -> str:
    """Return a clice.toml glob pattern matching `path` relative to `workspace` (worktree-safe)."""
    resolved = path.resolve()
    ws = workspace.resolve()
    if is_within(resolved, ws):
        return resolved.relative_to(ws).as_posix()
    try:
        return os.path.relpath(resolved, ws).replace("\\", "/")
    except ValueError:
        return resolved.as_posix()


def _strip_scoped_blocks(raw: bytes) -> bytes:
    def _replace(match: re.Match[bytes]) -> bytes:
        leading_nl, sep_flag = match.group(1), match.group(2)
        if leading_nl and not sep_flag:
            return leading_nl
        return b""

    return _SCOPED_LINT_STALE_RE.sub(_replace, raw)


def _atomic_write_bytes(target: Path, data: bytes) -> None:
    target.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(dir=target.parent, prefix=".clice-local-", suffix=".tmp")
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp_path, target)
    except BaseException:
        tmp_path.unlink(missing_ok=True)
        raise


@contextlib.contextmanager
def _exclusive_file_lock(lock_path: Path) -> Iterator[None]:
    lock_path.parent.mkdir(parents=True, exist_ok=True)
    handle = lock_path.open("a+b")
    fd = handle.fileno()
    try:
        if os.name == "nt":
            import msvcrt

            handle.seek(0, os.SEEK_END)
            if handle.tell() == 0:
                handle.write(b"0")
                handle.flush()
            while True:
                handle.seek(0)
                try:
                    msvcrt.locking(fd, msvcrt.LK_NBLCK, 1)
                    break
                except OSError:
                    time.sleep(0.02)
        else:
            import fcntl

            fcntl.flock(fd, fcntl.LOCK_EX)
        yield
    finally:
        try:
            if os.name == "nt":
                import msvcrt

                handle.seek(0)
                msvcrt.locking(fd, msvcrt.LK_UNLCK, 1)
            else:
                import fcntl

                fcntl.flock(fd, fcntl.LOCK_UN)
        except OSError:
            pass
        handle.close()


@contextlib.contextmanager
def scoped_clice_lint_config(
    workspace: Path,
    compdb_dir: Path,
    suppressed_patterns: Collection[str],
    *,
    tag_prefix: str = "__engrave_lint_scoped",
) -> Iterator[str]:
    """Serialize scoped clice lint via `.clice/.engrave-lint.lock` and a CRLF-safe `.clice/clice.local.toml` block."""
    ws_resolved = workspace.resolve()
    clice_dir = ws_resolved / ".clice"
    clice_dir_existed = clice_dir.exists()
    clice_dir.mkdir(parents=True, exist_ok=True)
    gitignore = clice_dir / ".gitignore"
    if not clice_dir_existed and not gitignore.exists():
        gitignore.write_text("*\n", encoding="utf-8")

    run_id = f"{os.getpid()}_{secrets.token_hex(4)}"
    cfg_tag = f"{tag_prefix}_{run_id}"
    rule_lines = [
        "[[rules]]",
        f"configuration = {json.dumps(cfg_tag)}",
        f"compile_commands = [{json.dumps(compdb_dir.resolve().as_posix())}]",
    ]
    if suppressed_patterns:
        pat_list = ", ".join(json.dumps(p) for p in sorted(set(suppressed_patterns)))
        rule_lines.extend(
            [
                "",
                "[[rules]]",
                f"configuration = {json.dumps(cfg_tag)}",
                f"patterns = [{pat_list}]",
                "lint = false",
            ]
        )
    body_bytes = ("\n".join(rule_lines) + "\n").encode("utf-8")

    lock_path = clice_dir / ".engrave-lint.lock"
    local_toml = clice_dir / "clice.local.toml"

    with _exclusive_file_lock(lock_path):
        had_file = local_toml.is_file()
        existing = _strip_scoped_blocks(local_toml.read_bytes()) if had_file else b""
        needs_sep = bool(existing) and not existing.endswith(b"\n")
        sep_tag = b" [SEP]" if needs_sep else b""
        prefix_sep = b"\n" if needs_sep else b""
        block = (
            prefix_sep
            + f"# BEGIN ENGRAVE_SCOPED_LINT {run_id}".encode("ascii")
            + sep_tag
            + b"\n"
            + body_bytes
            + f"# END ENGRAVE_SCOPED_LINT {run_id}\n".encode("ascii")
        )
        _atomic_write_bytes(local_toml, existing + block)

        prev_handlers: dict[int, object] = {}

        def _cleanup_on_signal(signum: int, _frame: object) -> None:
            raise KeyboardInterrupt(f"interrupted by signal {signum}")

        is_main_thread = True
        try:
            import threading

            is_main_thread = threading.current_thread() is threading.main_thread()
        except Exception:
            is_main_thread = False

        if is_main_thread:
            for sig_name in ("SIGINT", "SIGTERM"):
                sig = getattr(signal, sig_name, None)
                if sig is not None:
                    try:
                        prev_handlers[sig] = signal.getsignal(sig)
                        signal.signal(sig, _cleanup_on_signal)
                    except (OSError, ValueError):
                        pass

        try:
            yield cfg_tag
        finally:
            if is_main_thread:
                for sig, prev in prev_handlers.items():
                    try:
                        signal.signal(sig, prev)
                    except (OSError, ValueError):
                        pass
            if local_toml.is_file():
                current = local_toml.read_bytes()
                cleaned = _strip_scoped_blocks(current)
                if cleaned or had_file:
                    _atomic_write_bytes(local_toml, cleaned)
                else:
                    local_toml.unlink(missing_ok=True)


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
