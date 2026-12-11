# engrave-mcp

Native C++23 MCP host for the independent `engrave` engine (`vendor/engrave`; native Windows/Linux only, no WSL, no MSVC STL/`libstdc++` probing).

- Build: `pixi run --locked python scripts/bbuild.py --profile <release|debug|asan|tsan> build <targets>` (shared caches in `build/.bazel_*_cache`).
- Schema: regenerate `engrave_mcp/tools.json` via `tests/engrave_mcp_testing/generate_tool_schema.py` + `registry_dump`; never hand-edit.
- Verify: `pixi run --locked format-check`, `pixi run --locked lint`, `tests/run_lanes.py`, `tests/engine_gate.py [--quick]`.
- Git: `main`-only; `vendor/engrave` has zero upstream cherry-pickability constraint (fix in place; push engine `main` before bumping host SHA pin).
- Keep temp worktrees under `.worktrees/` and run outputs under `notes/runs/`. Read `AGENTS.local.md` (gitignored) if present.
