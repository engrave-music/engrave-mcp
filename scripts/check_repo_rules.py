#!/usr/bin/env python3
"""Enforce host C++, Python test-boundary, and markdown link invariants."""

from __future__ import annotations

import sys
from pathlib import Path

from engrave_mcp_testing.repo_rules import audit_repo

ROOT = Path(__file__).resolve().parents[1]


def main() -> int:
    errors = audit_repo(ROOT)
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print(f"repo rules: clean ({ROOT})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
