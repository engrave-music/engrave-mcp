"""Shared stdlib-only Bazel binary discovery helper for scripts/bbuild.py and scripts/bazel_server_mcp.py."""

from __future__ import annotations

import ntpath
import os
import shutil
from collections.abc import Mapping
from pathlib import Path


def _norm_win_dir(raw: str, *, use_host_resolve: bool) -> str:
    if use_host_resolve:
        try:
            return str(Path(raw).resolve()).casefold()
        except OSError:
            pass
    return ntpath.normpath(raw).casefold()


def sanitize_bazel_env(base_env: Mapping[str, str] | None = None, *, is_windows: bool | None = None) -> dict[str, str]:
    """Return an environment for Bazel with stable Windows bash resolution.

    On Windows, Bazel computes its JVM startup flag `-Dbazel.windows_unix_root`
    from `BAZEL_SH` or the first `bash.exe` on `PATH`. The `sill` MCP shell
    prepends its own directory (containing `bash.exe`) to `PATH` and sets
    `SILL_TOOLS_DIR=<sill_root>/tools`; stripping `<sill_root>` from `PATH` when
    `BAZEL_SH` is unset keeps startup options identical across `sill`, `pwsh`,
    and `bazel-server` MCP so invocations share the warm Bazel JVM.
    """
    env = dict(os.environ if base_env is None else base_env)
    nt = (os.name == "nt") if is_windows is None else is_windows
    if not nt or env.get("BAZEL_SH", "").strip():
        return env
    sill_tools = env.get("SILL_TOOLS_DIR", "").strip()
    if not sill_tools:
        return env
    path_key = next((key for key in env if key.upper() == "PATH"), None)
    if path_key is None or not env[path_key]:
        return env

    use_host_resolve = os.name == "nt"
    sill_root_raw = ntpath.dirname(ntpath.normpath(sill_tools))
    sill_roots = {
        ntpath.normpath(sill_root_raw).casefold(),
        _norm_win_dir(sill_root_raw, use_host_resolve=use_host_resolve),
    }
    sep = ";"
    kept = [
        entry
        for entry in env[path_key].split(sep)
        if entry
        and ntpath.normpath(entry).casefold() not in sill_roots
        and _norm_win_dir(entry, use_host_resolve=use_host_resolve) not in sill_roots
    ]
    env[path_key] = sep.join(kept)
    return env


def find_bazel(root: Path) -> str:
    """Locate bazelisk/bazel, checking the Pixi environment first and PATH second.

    `root` may be either a workspace directory containing `.pixi/envs/default`
    or a Pixi environment prefix directly.
    """
    for prefix in (root / ".pixi/envs/default", root):
        for rel in (
            "Library/bin/bazelisk.exe",
            "bin/bazelisk",
            "Library/bin/bazel.exe",
            "bin/bazel",
        ):
            cand = prefix / rel
            if cand.is_file():
                return str(cand)
    for exe in ("bazelisk", "bazel"):
        found = shutil.which(exe)
        if found:
            return found
    raise FileNotFoundError(f"bazelisk/bazel not found for {root}; run `pixi install`")
