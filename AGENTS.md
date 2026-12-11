# engrave-mcp

Native C++23 MCP host for the independent `engrave` engine (`vendor/engrave` submodule; MuseScore 4.6–5.0 interop, native Windows/Linux only, no WSL, no MSVC STL/`libstdc++` probing).

- Build: `pixi run --locked python scripts/bbuild.py --profile <release|debug|asan|tsan> build <targets>` (shared caches in `build/.bazel_*_cache`).
- Schema: regenerate `engrave_mcp/tools.json` from `registry_dump` (validated by `registry_check`); never hand-edit it.
- Module deps: `bazel/module_deps.bzl` (host and engine) is generated from `import` lines by `vendor/engrave/tools/gen_module_deps.py`; `bbuild.py` regenerates it, `engine_gate.py` checks it; never hand-edit module deps in BUILD.
- Verify: `pixi run --locked format-check`, `pixi run --locked lint`, `tests/run_lanes.py`, `tests/engine_gate.py [--quick]`.
- Git: `main`-only long-lived branch; `vendor/engrave` has zero upstream cherry-pickability constraint (fix in place; push engine `main` before bumping host SHA pin).
- Discipline: edit only assigned files; separate executed vs source-reviewed claims; no tautological comments or tests; keep temp worktrees under `.worktrees/` and outputs under `notes/runs/`.
- Read `AGENTS.local.md` (gitignored) if present.
