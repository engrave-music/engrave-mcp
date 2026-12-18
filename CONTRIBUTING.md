# Contributing to engrave-mcp

Thank you for your interest in contributing to `engrave-mcp`.

## Development Environment

`engrave-mcp` is a native C++23 project built with Bazel (via a hermetic
`xclang` toolchain) and managed with [Pixi](https://pixi.sh/). Native Windows
and Linux are supported (no WSL, no host MSVC STL or `libstdc++` probing).

```bash
git clone --recursive https://github.com/engrave-music/engrave-mcp.git
cd engrave-mcp
pixi install --locked
pixi run --locked python scripts/bootstrap.py --soundfont
pixi run --locked python scripts/prepare.py
```

## Common Commands

- **Build (host binaries)**:
  ```bash
  pixi run --locked python scripts/bbuild.py --profile release -j 12 build //:host_binaries
  ```
  Supported profiles: `release`, `dist`, `debug`, `releasedbg`, `asan`, `tsan`
  (`tsan` is Linux/macOS only). Shared Bazel caches live under
  `build/.bazel_repo_cache` and `build/.bazel_disk_cache`.
- **Format & Format Check**:
  ```bash
  pixi run --locked format .
  pixi run --locked format-check
  ```
- **Lint & Repo Rules**:
  ```bash
  pixi run --locked lint
  pixi run --locked check-rules
  ```
- **Host Acceptance Lanes**:
  ```bash
  pixi run --locked python tests/run_lanes.py --output notes/runs/dev
  ```
  Pass `--list-lanes` to inspect available lanes or `--group ci` for the CI
  subset.
- **Packaging & Release Unit Tests**:
  ```bash
  pixi run --locked python tests/test_packaging.py
  pixi run --locked python tests/test_release.py
  ```
- **Engine Gate (when modifying `vendor/engrave`)**:
  ```bash
  pixi run --locked python tests/engine_gate.py --quick --output notes/runs/engine-gate
  ```

## Tool Schema

Never hand-edit `engrave_mcp/tools.json`. After changing tool definitions in
C++, rebuild `registry_dump` and regenerate the schema:

```bash
pixi run --locked python scripts/bbuild.py --profile release build registry_dump
pixi run --locked python tests/engrave_mcp_testing/generate_tool_schema.py \
  --dump build/release/registry_dump --schema engrave_mcp/tools.json
```

(Use `build/release/registry_dump.exe` on Windows.)

## Engine Submodule (`vendor/engrave`)

`vendor/engrave` is a pinned submodule pointing to
[engrave-music/engrave](https://github.com/engrave-music/engrave). When a change
spans the engine and host, land and push the engine commit on `main` first,
then update the submodule pointer in `engrave-mcp`.

## Pull Request Expectations

- Keep PRs focused and include tests for new behavior or bug fixes.
- Ensure `pixi run --locked format-check`, `pixi run --locked lint`,
  `pixi run --locked check-rules`, `pixi run --locked python scripts/bbuild.py module-deps --check`,
  and the relevant `tests/run_lanes.py` lanes pass cleanly.
- All contributions to `engrave-mcp` are licensed under `GPL-3.0-only` (see
  [LICENSE](LICENSE) and [NOTICE](NOTICE)).
