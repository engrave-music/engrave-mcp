#!/usr/bin/env python3
"""Enforce host C++, Python test-boundary, and markdown link invariants."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

from engrave_mcp_testing.repo_rules import audit_repo

ROOT = Path(__file__).resolve().parents[1]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--doc-paths", action="store_true", help="also require backticked source/build paths in docs to exist"
    )
    args = parser.parse_args(argv)
    errors = audit_repo(ROOT, doc_paths=args.doc_paths)
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print(f"repo rules: clean ({ROOT})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
