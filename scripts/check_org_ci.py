#!/usr/bin/env python3
"""Check the latest GitHub Actions CI run on `main` across engrave-music repos.

Examples:
    python scripts/check_org_ci.py
    python scripts/check_org_ci.py --repo engrave-music/bazel-registry
    python scripts/check_org_ci.py --strict-in-progress

Exits 0 when every checked repository's latest `main` CI run concluded with
success (or is currently in progress unless `--strict-in-progress` is passed).
Exits 1 and prints failed job names and error excerpts whenever any repo is red.
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

DEFAULT_REPOS = (
    "engrave-music/bazel-registry",
    "engrave-music/loia",
    "engrave-music/engrave",
    "engrave-music/engrave-mcp",
)
ERROR_LINE_RE = re.compile(r"ERROR:|error:|##\[error\]")


def _gh_json(*args: str) -> object:
    out = subprocess.check_output(["gh", *args], text=True, encoding="utf-8")
    return json.loads(out)


def check_repo(repo: str, workflow: str, branch: str) -> dict:
    runs = _gh_json(
        "run",
        "list",
        "-R",
        repo,
        "--branch",
        branch,
        "--workflow",
        workflow,
        "--limit",
        "1",
        "--json",
        "databaseId,headSha,headBranch,status,conclusion,displayTitle,url,createdAt",
    )
    if not isinstance(runs, list) or not runs:
        return {"repo": repo, "state": "missing", "detail": f"no {workflow} run on {branch}"}
    run = runs[0]
    status = run.get("status", "")
    conclusion = run.get("conclusion", "") or ""
    info = {
        "repo": repo,
        "id": run.get("databaseId"),
        "sha": (run.get("headSha") or "")[:10],
        "title": run.get("displayTitle", ""),
        "status": status,
        "conclusion": conclusion,
        "url": run.get("url", ""),
    }
    if status != "completed":
        info["state"] = "in_progress"
        return info
    if conclusion == "success":
        info["state"] = "ok"
        return info

    info["state"] = "failed"
    view = subprocess.run(
        ["gh", "run", "view", str(info["id"]), "-R", repo, "--log-failed"],
        text=True,
        encoding="utf-8",
        errors="replace",
        capture_output=True,
    )
    excerpt = [line for line in view.stdout.splitlines() if ERROR_LINE_RE.search(line)][:15]
    info["error_lines"] = excerpt or view.stdout.splitlines()[-15:]
    return info


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--repo",
        action="append",
        dest="repos",
        help="Repository to check (repeatable; defaults to all 4 core engrave-music repos)",
    )
    parser.add_argument("--workflow", default="CI", help="Workflow name (default: CI)")
    parser.add_argument("--branch", default="main", help="Branch name (default: main)")
    parser.add_argument(
        "--strict-in-progress",
        action="store_true",
        help="Exit non-zero if a repo's latest run is still queued/in progress",
    )
    args = parser.parse_args(argv)
    repos = tuple(args.repos) if args.repos else DEFAULT_REPOS

    with ThreadPoolExecutor(max_workers=len(repos)) as pool:
        results = list(pool.map(lambda r: check_repo(r, args.workflow, args.branch), repos))

    exit_code = 0
    for res in results:
        state = res["state"]
        if state == "ok":
            print(f"[PASS] {res['repo']} ({res['sha']}): {res['title']}  {res['url']}")
        elif state == "in_progress":
            print(f"[RUN ] {res['repo']} ({res['sha']}): {res['status']} — {res['title']}  {res['url']}")
            if args.strict_in_progress:
                exit_code = 1
        elif state == "missing":
            print(f"[MISS] {res['repo']}: {res['detail']}", file=sys.stderr)
            exit_code = 1
        else:
            print(
                f"[FAIL] {res['repo']} ({res['sha']}): {res['conclusion']} — {res['title']}  {res['url']}",
                file=sys.stderr,
            )
            for line in res.get("error_lines", ()):
                print(f"       {line}", file=sys.stderr)
            exit_code = 1
    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())
