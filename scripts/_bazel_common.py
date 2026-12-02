"""Shared stdlib-only Bazel binary discovery helper for scripts/bbuild.py and scripts/bazel_server_mcp.py."""

from __future__ import annotations

import shutil
from pathlib import Path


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
