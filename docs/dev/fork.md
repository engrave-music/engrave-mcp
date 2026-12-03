# Engine Repository and Branching

Development spans two repositories: the host (`engrave-mcp`) and the engine
submodule (`vendor/engrave`, maintained as an independent engine at
`https://github.com/engrave-music/engrave`, originally forked from MuseScore
core). Both use `main` as the single long-lived integration branch and reserve
tags for formal releases.

## Host Repository (`engrave-mcp`)

- `main` is the only long-lived branch and tracks `origin/main`
  (`https://github.com/engrave-music/engrave-mcp`).
- Develop on short-lived topic branches (`feat/...`, `fix/...`, `cleanup/...`).
  Merge to `main` once verified, then delete the topic branch.
- Reserve tags for formal version releases (`v<version>`).
- Exchange commits across machines by pushing and fetching branches through Git
  remotes, never via git bundles or copied worktrees. Before deleting a remote
  topic branch, verify its commits are contained in `main`; preserve unmerged
  work and frozen `upstream/*` reference branches.

## Engine Repository (`vendor/engrave`)

`engrave` is a native, headless C++23 score engraving and audio playback engine
library, free of GUI and desktop dependencies, consumed by the host as a
shallow submodule.

### Historical Provenance & Independence

`engrave` originated from upstream MuseScore commit `32f0a26e5b`, with the
MuseScore framework (commit `da3885cb`) absorbed into `muse/`, and later ported
a bounded set of 5.0 engraving items (`6ddac86873..392fee41ae`, covering
read/write and layout fixes, user-authored stave-sharing maps, and Jianpu
numbered notation from `32f0a26e5b..08d70c1a6a`).

Going forward, `engrave` evolves as a **fully independent engine**:

- **Zero upstream cherry-pickability constraint**: Do not preserve upstream
  MuseScore file layouts, class hierarchies, container types, UTF-16 strings,
  or desktop abstractions for merge/cherry-pick ease. If an upstream MuseScore
  bugfix or engraving behavior is ever desired, read it as a specification and
  re-implement it idiomatically in our architecture.
- **One owned codebase**: `engrave/`, `src/`, and `muse/` are all first-class
  owned code — never treat `src/` or `muse/` as an untouchable upstream layer
  to wrap around. Actively dissolve `muse/framework/global` into `@loia`,
  unify on UTF-8 `loia::String`/`StrView`, strip desktop/UI/interactive
  leftovers (`UndoStack`, cursor/selection/palette/accessibility/messagebox),
  and incrementally modernize `src/engraving/dom` and `rendering` toward
  data-oriented pools, handles, and passes.
- **Tiered parity**: Keep all supported formats (`.mscz`/`.mscx` 4.6–5.0,
  MusicXML, MIDI, MNX, Guitar Pro/PowerTab, PDF/PNG/SVG, WAV/FLAC/Opus/MP3)
  and notation domains working cleanly. Pure structural refactors must keep
  all golden artifacts identical (`tests/gate.py` / `test_playback_dod.py`);
  intentional trims, simplifications, or bugfixes may update goldens when
  musical fidelity and MuseScore 4.6–5.0 roundtrip interop are verified and
  justified.

### Engine Structure

- `MODULE.bazel`, `BUILD.bazel`, `bazel/`: Standalone Bazel targets
  (`//:engrave` over `//:engrave_core` and `//:engrave_audio`), isolated version
  metadata (`@engrave_config//:muse_generated`), toolchain/registry config
  (`bazel/engrave.bazelrc`, resolving `xclang` and third-party Bzlmod modules from
  `https://raw.githubusercontent.com/engrave-music/bazel-registry/main`), and
  relocatable Clang binary PCH (`bazel/pch/engraving_pch.h`).
- `//:engine_tests` (`BUILD.bazel`): Public API, import, playback, and adapter
  regression suites.
- `engrave/include/engrave/`: Public C++ header interface (`engrave.h`,
  `engine.h`, `document.h`, `output.h`, `audio.h`, `edit.h`, `query.h`,
  `music.h`, `handle.h`, `value.h`, `describe.h`, `export_warning.h`,
  `error.h`, `fn.h`, `fs.h`, `version.h`, plus `ops/*.h` and
  `testing/write470.h`). Host code includes only headers under this directory
  tree.
- `engrave/assets.json` and `tools/install_assets.py`: Runtime asset manifest
  and standalone installer reading committed Git blobs via
  `git cat-file --batch`.
- `docs/`: Engine design and contract documentation (`code-style-guide.md`,
  `playback.md`, `playback-harness.md`, `mnx.md`, `write470.md`, `assets.md`).

### Repository Rules

- **Forward-only history**: `main` tracks `origin/main`
  (`https://github.com/engrave-music/engrave.git`) and moves forward strictly through
  reviewed commits and merges. Force-pushes and rebases of published history are
  prohibited.
- **No bulk upstream merges**: Reference branches `upstream/musescore` and
  `upstream/muse-framework` are frozen historical snapshots; never merge them.
- **Pin by SHA**: Every `vendor/engrave` pin in the host points to a commit on
  engine `main`. Submodule pins are never tagged.
- **Branch hygiene**: Topic branches (`feat/...`, `fix/...`, `refactor/...`)
  merge into `main` and are deleted.

To inspect deeper history in the shallow submodule checkout without altering the
pin:

```bash
git -C vendor/engrave fetch --deepen=256 origin main
```

## Bumping the Engine Pin

1. Validate per-step engine changes with `tests/engine_gate.py --quick` (or
   `vendor/engrave/tests/gate.py --quick`), and run the full engine gate,
   default host lanes, and validation on both Windows and Linux before bumping
   the pin.
2. Push the engine commit to fork `main` first
   (`git -C vendor/engrave push origin main`) so the public submodule reference
   resolves before or when the host commit is pushed.
3. Update the gitlink in the host repository:
   ```powershell
   git add vendor/engrave
   ```
4. Record the validation evidence in the host bump commit message:
   - Submodule commit range (`<old-sha>..<new-sha>`)
   - Summary of changes included in the bump
   - Engine gate results (`tests/engine_gate.py` or fork `tests/gate.py`) on
     Windows and Linux
