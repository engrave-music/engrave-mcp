# engrave-mcp

Native C++ MCP host for the `engrave` engine, an independent headless engraving
and playback engine originally forked from MuseScore core
(`github.com/engrave-music/engrave`, consumed as the submodule `vendor/engrave`).

## Goal & Scope

- Give LLM agents a tool to compose music, with enough MuseScore 4.6–5.0
  interop that agent-made scores can be edited by humans in MuseScore and vice
  versa.
- Full MuseScore compatibility and legacy formats are non-goals: only MuseScore
  4.6+ scores open, and nothing is kept or validated solely because MuseScore
  has it.
- Keep all supported input/export formats (`.mscz`/`.mscx` 4.6–5.0, MusicXML,
  MIDI, MNX, Guitar Pro/PowerTab, PDF/PNG/SVG, WAV/FLAC/Opus/MP3) and all
  music-notation domains, while actively stripping desktop/UI/interactive
  leftovers (`UndoStack`/`UndoCommand`, interactive cursor/selection/palette,
  accessibility, messageboxes, UI-only properties, dead compat/DI layers).
- Native compilation only: no Node.js, WASM, desktop MuseScore install,
  computer use, screenshots, or simulated input.

## Repository & Engine Independence

- Keep `main` as the only long-lived branch in both repositories; merge and
  delete topic branches, and reserve tags for formal releases (`docs/dev/fork.md`).
- `vendor/engrave` is an **independent engine** with **zero upstream
  cherry-pickability constraint** (no bulk upstream merges; never force-push
  `main`). Upstream MuseScore is only a historical origin and occasional
  behavior/spec reference to re-implement idiomatically in our architecture.
- Pin commits on `vendor/engrave` `main` by SHA with no pin tags; push engine
  `main` before pushing a host commit that bumps `vendor/engrave`, and record
  the commit range and validation evidence in the host bump commit message.
- Move commits between machines by pushing and fetching branches, never git
  bundles or copied worktrees.

## Build, Validation & Workspace

- Build system: Bazel + hermetic `xclang` (Clang 23 + bundled `libc++` +
  `compiler-rt` + `lld`, C++23) on both Windows (targeting the MSVC ABI via
  `x86_64-pc-windows-msvc`) and Linux (glibc sysroot via
  `x86_64-unknown-linux-gnu`). Neither MSVC STL nor GCC `libstdc++` is used
  anywhere — never analyze, probe, or compile-check against host MSVC STL or
  `libstdc++` headers. The codebase is actively migrating away from `libc++` to
  our own zero-STL `loia` library (`@loia`, `<loia/...>`). The engine build
  lives in `vendor/engrave` (`MODULE.bazel`, `BUILD.bazel`, `bazel/`); the host
  build consumes `@engrave`. Validate on both native Windows (`pixi run` /
  `scripts/verify_milestone.py`) and native Linux — never use WSL.
- Build with `scripts/bbuild.py --profile <release|dist|debug|releasedbg|asan|tsan>` into
  `build/<profile>`. Do not bypass `scripts/bbuild.py`'s shared Bazel caches
  (`build/.bazel_repo_cache` and `build/.bazel_disk_cache`).
- **One unified engine (no "old vs. modern" split)**: `engrave/`, `src/`, and
  `muse/` in `vendor/engrave` are all first-class owned code. Fix, replace, or
  delete legacy code directly in place instead of building adapter layers
  around it. Actively dissolve remaining `muse/framework/global` shims into
  `@loia`, keep production code on direct UTF-8 `@loia` + `muse::text_ops`
  (`muse::String`, `ByteArray`, `AsciiStringView`, `StringList`, all prod
  `std::` containers, and prod `std::unique_ptr`/`std::shared_ptr`/`std::weak_ptr`
  are retired in favor of `loia::Box`/`loia::Arc` and transitional `OwnedPtr<T>`;
  UTF-16 stays isolated strictly at Win32 OS and XML/legacy importer ingress
  seams), strip desktop/UI leftovers, and build on the retired DOM vtable layer
  (`!__is_polymorphic(EngravingObject)` at 48 B, `EngravingItem` at 136 B,
  `Segment` at 360 B, `ItemLayoutData` <= 144 B, `SourceHandle` at 16 B,
  `DomId` at 8 B, static `ElementType` dispatch tables + pool-aware C++20
  destroying delete), retired layout-owned artifact DOM layer (38 classes
  replaced by value structs on owner `LayoutData`, 48 B tagged `ShapeElement`,
  `PaintSortEntry` paint pipeline, `RetireScope`/`shape_borrowers_` deleted;
  105 concrete DOM types remaining), completed dense score backbone (value
  `Measure::mstaves_`, dense `MeasureBaseList` + 4 B `ticks_`, dense
  `SegmentList` + `SegmentKey`, compact bitmask + `SmallVec` `Segment::elist_`
  - lazy `pre_appended_items_`), completed typed generational DOM
    pools/handles (all 105 concrete DOM types in `TypedDomPool<T>` via
    `DomPoolStore` + `LayoutDomPool`, `EIDRegister` & `LinkGroupPool` unified on
    8 B `DomId`, 0 raw stored authored DOM pointers across all 105 concrete DOM
    classes), and completed Phase 6E engine-level `ScoreCheckpoint` rollback
    (universal shallow pool snapshots with COW `meta_tags_`/`automation_data_`,
    retiring `EditDeltaLog`, `RollbackSnapshot`, and `MscMemoryArchive`).
- **Tiered parity & validation**: Pure structural, container, and ownership
  refactors must preserve all 251 golden artifacts identically via the engine
  gate (`vendor/engrave/tests/gate.py`, wrapped by `tests/engine_gate.py`:
  `--quick` per step, full gate at milestones and engine bumps) and, for
  playback changes, the 4-dump identity harness
  (`vendor/engrave/tests/integration/test_playback_dod.py`). Intentional
  feature trims, simplifications, or bugfixes may update goldens when musical
  fidelity, audio quality, and MuseScore 4.6–5.0 interop are verified and the
  delta is justified. Goldens live in `vendor/engrave/tests/data/golden` with
  the hash-pinned allow-list in `vendor/engrave/tests/data/golden/allow.json`.
- Directory hygiene:
  - Pin upstream revisions; keep downloads in ignored `.upstream/` and runtime
    assets in `.runtime/`.
  - Working notes and transcripts belong in ignored `notes/`; gate and lane
    `--output` directories go under `notes/runs/<name>`; durable decisions go in
    `docs/dev/`.
  - Temporary worktrees and review clones go under ignored `.worktrees/<name>`
    inside the checkout — never at drive roots, in `$TEMP`, or beside the
    repository. Do not junction or symlink into the main checkout; call the main
    checkout's `.pixi/envs/default/python.exe` by path. Remove worktrees when
    done (`git worktree remove`, then delete the directory).

## Documentation Map

- Design and rationale: [docs/dev/design.md](docs/dev/design.md)
- Tool contract: [docs/dev/tools.md](docs/dev/tools.md)
- Build, formatting, and linting: [docs/dev/build.md](docs/dev/build.md)
- Validation and test lanes: [docs/dev/validation.md](docs/dev/validation.md)
- Engine fork and branching: [docs/dev/fork.md](docs/dev/fork.md)
- Filesystem scope and triage: [docs/dev/scope.md](docs/dev/scope.md)
- Open defects and limitations: [docs/dev/defects.md](docs/dev/defects.md)
- Code style guide: [docs/dev/code-style-guide.md](docs/dev/code-style-guide.md)
- `loia` contracts: `docs/contracts.md` in `github.com/engrave-music/loia` (summary in [code-style-guide.md](docs/dev/code-style-guide.md#loia-contracts))

## Engineering Discipline

- **Multi-worker safety**: Edit only assigned files and never revert other
  workers' changes.
- **Credentials**: Do not print credentials or read credential files; use
  existing CLI authentication.
- **Evidence**: State which claims are source-reviewed, compiled, or actually
  executed; never conflate them.
- **No tautologies**: Tautological labels, tests, and comments are harmful — do
  not add them, and remove them when touching code. Comments explain _why_ or
  state an invariant, never restate code or names. Tests check behavior against
  an independent expectation (fixture, golden, hand-computed value), never the
  implementation against itself. No section banners or doc lines that only
  repeat identifiers.
- **Documentation freshness**: Treat stale or misleading docs as high-priority
  defects — outdated architecture claims, obsolete quotas, or wrong commands
  poison future agents' assumptions. Update affected docs in the same milestone
  as behavior changes, and fix stale docs whenever spotted.
- **`loia` contracts**: Types stored in `loia::` sum types and containers must
  have `noexcept` destructors and `noexcept` move operations; binary `==`/`<`
  operators, custom comparators, key-equality predicates, and hashers (including
  lambdas) invoked by `loia::` containers or algorithms must be `noexcept`. See
  `docs/contracts.md` in `engrave-music/loia` and
  [docs/dev/code-style-guide.md](docs/dev/code-style-guide.md#loia-contracts).
- **Commits**: Commit each verified milestone as it is reached. Keep review
  fixes in small follow-up commits; do not defer all commits to the end.

## Local Overrides

If `AGENTS.local.md` (gitignored) exists in the repository root, read and follow
it for machine-specific workflows, lab hosts, mirrors, and local model/review
preferences. Local-only reference docs live in `docs/do_not_commit/`
(gitignored).
