# Validation

Validation is tiered and execution-based:

- **Per step**: Build, run the tests the change can affect, and run
  `tests/engine_gate.py --quick` when engine code changed.
- **At milestones and engine bumps**: Run the full engine gate
  (`tests/engine_gate.py` without `--quick`), the default host lanes
  (`tests/run_lanes.py`), and validate on both native Windows and native Linux.
- **Evidence hygiene**: State which claims are **executed** and which are
  **source-reviewed**; never conflate them.

Run outputs (`--output` for lanes and the gate) go under `notes/runs/<name>`
(gitignored), never under `.runtime/`, which holds runtime assets only.

## Building for Tests

`tests/run_lanes.py` builds the targets selected lanes need before running them
(`--no-build` skips the build; `--profile` selects `build/<profile>`, defaulting
to `release`). All `scripts/bbuild.py` profiles share `build/.bazel_repo_cache`
and `build/.bazel_disk_cache`; see [build.md](build.md) for profile builds and
standalone test targets.

## Test Layout

- `tests/integration/`: Standalone executable integration scripts. Never imported
  as Python modules; integration directories must not contain `__init__.py`.
- `tests/engrave_mcp_testing/`: Shared host helper package, installed in
  editable mode into `.pixi/envs/default` during `pixi install`. Shared engine
  helpers live in `engrave_testing` (`vendor/engrave/tests/engrave_testing/`).
- `tests/benchmarks/`: Performance, latency, and RSS benchmarks.
- `tests/data/`: Host-specific test fixtures.

## Running a Single Test Directly

Because `pixi install` installs `engrave-host-testing` and `engrave-testing` in
editable mode into the Pixi environment, run scripts via `pixi run python`
without setting `PYTHONPATH` or manually adjusting `PATH`:

```bash
pixi run python tests/integration/test_mcp_smoke.py
```

### Windows Manifest Verification

The default `windows_manifest` lane runs
`tests/integration/test_windows_manifest.py --build-dir <build-dir>`, using the
Windows SDK `mt.exe` to extract embedded manifests from `engrave-mcp.exe`,
`engrave-mcp-test.exe`, and `engrave_output_test.exe`. It requires `SegmentHeap`
and UTF-8 under `application/windowsSettings` plus `asInvoker` (Windows ignores
misplaced elements, so the check fails if placement is wrong). Off Windows, the
lane skips.

## Running Lanes

```powershell
pixi run python tests/run_lanes.py `
  --engine-source vendor/engrave `
  --assets .runtime/assets `
  --soundfont .runtime/soundfonts/FluidR3Mono_GM.sf3 `
  --output notes/runs/lanes -j 4
```

Key options and scheduling behavior:

- **Target & lane selection**: `--profile` selects `build/<profile>` (default:
  `release`), `--build-dir` overrides it, `--no-build` skips building, `--only
lane1,lane2` runs a subset (including opt-in lanes), and `--list-lanes` prints
  the selected lane schedule with scheduling mode without requiring runtime
  paths. The runner verifies line endings, native include boundaries, and
  required binaries before starting.
- **Parallel vs. exclusive lanes**: Parallel lanes run in a thread pool
  (`-j` / `--jobs`, default half CPU count clamped to 2–8; `-j 1` runs
  sequentially), each with its own `<output>/<lane>/cwd`, `tmp`, and
  `<output>/<lane>.log`. After parallel lanes drain, exclusive lanes run one at
  a time so concurrent work does not skew latency measurements or share working
  state. Avoid unrelated builds or benchmarks when measuring timing.
- **Default host lanes**:
  - Parallel: `native_includes`, `windows_manifest`, `host_api`, `tool_schema`,
    `transport`, `cli`, `mcp_smoke`, `version_info`, `package_strip`,
    `audio_budget`
  - Exclusive: `async_session` (runs `test_async_session.py` and
    `test_audio_lane.py` against `engrave-mcp-test`), `live_export`
    (publication/cancellation/limits/UTF-8 path/report delivery checks),
    `live_audio` (live audio parity, reuse, cancellation, and watchdog checks)
- **Opt-in lanes** (`--only`): Excluded from default runs because they test
  stress/cancellation limits (`document_stress`, `live_queued_cancel`,
  `transport_wakeup`) or mutate source files and rebuild (`bazel_incremental`,
  which must run in an isolated `.worktrees/` clone).

### Windows Output Roots and Path Limits

On Windows, standard `MAX_PATH` limits (260 characters) can cause I/O errors
during staging and atomic publication when nested directories (such as
`.engrave-stage-*` and `report-delivery/fault-*`) are created. Always use a
short `--output` root such as `notes/runs/w`.

## Engine Gate

The engine owns its standalone public boundary gate in
`vendor/engrave/tests/gate.py`. The host wrapper at `tests/engine_gate.py`
builds `engine_tests` into `build/<profile>` via `scripts/bbuild.py` by default,
defaults to `--pixi-manifest pixi.toml`, and shares `build/.bazel_repo_cache`
and `build/.bazel_disk_cache`:

```bash
pixi run python tests/engine_gate.py --engine-source vendor/engrave \
  --assets .runtime/assets \
  --soundfont .runtime/soundfonts/FluidR3Mono_GM.sf3 \
  --output notes/runs/gate --quick
```

- `--quick` skips the `engine-audio` corpus check for faster per-step
  verification; omit `--quick` at milestones and engine bumps.
- `--no-audio` runs GTest, asset and MNX checks, and compares 226 outputs across
  25 fixtures. Add `--goldens-only` to run just the asset manifest and golden
  checks.
- Always pass a fresh `--output` directory under `notes/runs/<name>`; existing
  capture directories are rejected.
- The gate executes `engrave_core_tests` (API, handles, describe, read, ops,
  import, MNX, diagnostics, and I/O boundary suites across GTest shards),
  `engrave_output_test`, upstream playback/MPE suites, installer tests, asset
  manifest verification, and golden comparisons (`golden.py` +
  `vendor/engrave/tests/data/golden/allow.json`).

## CI

Both CI workflows run on pushes to `main`, pull requests, and manual dispatch.

- **`checks`** (Ubuntu, Pixi): Verifies the submodule pin, Bazel inputs
  (`scripts/check_build_inputs.py`), and native include boundaries, runs
  `pixi run format-check`, then validates packaging notices
  (`scripts/package_windows.py --check-notices`,
  `scripts/package_linux.py --check-notices`) and binary-free Python checks
  (`tests/integration/test_native_includes.py`, `tests/test_engine_gate.py`,
  `tests/test_bbuild.py`, `tests/test_packaging.py`, `tests/test_release.py`).
- **`build-test`** (Windows and Linux, Bazel + `xclang`): Builds `engrave_mcp`,
  `engrave_mcp_test`, `registry_dump`, `registry_check`, `host_api_test`,
  `staging_test`, and (on Linux) `publication_test`, then runs `staging_test`,
  `publication_test`, `host_api_test` (using the in-repo
  `vendor/engrave/tests/data/engine_audio/sine.sf2` so CI downloads no
  SoundFonts), and host integration checks (`cli`, `version_info`, `transport`,
  `audio_lane` via `engrave-mcp-test` + `sine.sf2`, `package_strip`, plus
  `windows_manifest` on Windows).
- The host **`asan`** job on Linux builds `engrave_mcp`, `engrave_mcp_test`,
  `registry_test`, `staging_test`, `publication_test`, `host_api_test`,
  `engrave_core_tests`, `engrave_output_test`, and `engrave_output_probe` with
  `--profile asan`. It runs those binaries plus `cli`, `transport`, and
  `audio_lane` with ASan, LSan, and UBSan, using four shards for
  `engrave_core_tests`, two shards for `engrave_output_test` (with `sine.sf2`
  and a generated second sine SoundFont), and `sine.sf2` for the host audio
  checks.
- The host **`tsan`** job on Linux builds `engrave_mcp`, `engrave_mcp_test`,
  `host_api_test`, `engrave_output_test`, and `engrave_output_probe` with
  `--profile tsan` and runs `host_api_test`, `transport`, `audio_lane`, and two
  shards of `engrave_output_test` (with the two sine SoundFonts) under
  ThreadSanitizer.
- The **fork workflow** at `vendor/engrave/.github/workflows/ci.yml` includes a
  Linux **`python-checks`** job (asset installer, PID generator, Bazel MCP, cache
  pruning, golden inventory, MNX codegen, and playback witness checks), plus
  Windows and Linux **`build-test`** jobs running release unit tests (including
  `engrave_output_test` with the two sine SoundFonts), MNX schema validation of
  exported fixtures, and the SoundFont-free golden comparison. Its Linux
  **`asan`** job runs four core shards, two `engrave_output_test` shards, MNX
  schema validation, both upstream GTest suites, and the SoundFont-free golden
  probes with ASan, LSan, and UBSan; its Linux **`tsan`** job runs two
  `engrave_output_test` shards with ThreadSanitizer. Each sanitizer job uses a
  disk cache key distinct from its release job.
- The [release workflow](../../.github/workflows/release.yml) validates the host
  version and runs the 20-cycle MCP and audio smoke test against each unpacked
  Windows and Linux release binary with a clean runtime environment. A manual
  dispatch exercises packaging and smoke verification without publishing a release.
- **Manual milestone checks** include the full engine gate
  (`tests/engine_gate.py`), the default host lanes (`tests/run_lanes.py`),
  opt-in lanes, benchmarks, and engine naming lint.

## Timing Measurements and Benchmarks

- **Dense-audio cancellation**: The engine test measures
  request-to-first-cancellation-observation (p95 <= 5 ms, max <= 10 ms)
  separately from observation-to-return including synchronous cleanup (p95 <=
  50 ms, max <= 100 ms).
- **Benchmark scripts**:
  - `tests/benchmarks/bench_export_latency.py`: warm/cold render and score
    export latency and phase breakdown
  - `tests/benchmarks/bench_live_audio.py`: warm/cold audio synthesis latency
    and RSS
  - `tests/benchmarks/bench_document_lifetime.py`: open, cold-to-PDF, and
    long-run drift
  - `tests/benchmarks/bench_export_rss.py`: RSS memory sampling across export
    cycles
  - `tests/benchmarks/bench_audio_distribution.py`: repeated audio synthesis
    measurement distribution
  - `tests/integration/test_bazel_incremental.py`: incremental build and schema
    regeneration behavior

Benchmark claims must retain raw samples, phase timings, hardware
specifications, and environment conditions.

## What Is Not Covered

- No hard process-memory bound: export quotas enforce logical file output
  limits, not process RSS limits.
- No hard audio latency p95 guarantee under host contention.
- No macOS or non-x86_64 platform validation.
- Missing opt-in binaries fail closed: running the full suite requires compiling
  the optional engine test targets.
