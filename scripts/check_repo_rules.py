#!/usr/bin/env python3
"""Check host C++ declarations and ownership rules, Python test boundaries, and markdown links."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

from engrave_mcp_testing.repo_rules import audit_repo

ROOT = Path(__file__).resolve().parents[1]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--no-doc-paths",
        dest="doc_paths",
        action="store_false",
        default=True,
        help="skip checking that backticked source/build paths in docs exist",
    )
    parser.add_argument("--doc-paths", action="store_true", dest="doc_paths", help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    errors = audit_repo(ROOT, doc_paths=args.doc_paths)
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print(f"repo rules: clean ({ROOT})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
