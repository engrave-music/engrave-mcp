"""Shared repository and test data locations."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parents[2]
DATA_ROOT = REPO_ROOT / "vendor/engrave/tests/data"
INPUT_ROOT = DATA_ROOT / "inputs"
GOLDEN_ROOT = DATA_ROOT / "golden"
WINDOWS_GOLDEN_ROOT = GOLDEN_ROOT / "windows"
LINUX_GOLDEN_ROOT = GOLDEN_ROOT / "linux"
TOOLS_JSON_PATH = REPO_ROOT / "engrave_mcp/tools.json"


def load_tools_json(root: Path = REPO_ROOT) -> list[dict[str, Any]]:
    """Load the checked-in engrave_mcp/tools.json schema list."""
    return json.loads((root / "engrave_mcp/tools.json").read_text(encoding="utf-8"))


def load_tools_by_name(root: Path = REPO_ROOT) -> dict[str, dict[str, Any]]:
    """Load engrave_mcp/tools.json indexed by tool name."""
    return {tool["name"]: tool for tool in load_tools_json(root)}
