<div align="center">
  <picture>
    <source
      media="(prefers-color-scheme: dark)"
      srcset="https://raw.githubusercontent.com/engrave-music/.github/main/assets/logo/engrave-music-dark-framed.svg"
    />
    <source
      media="(prefers-color-scheme: light)"
      srcset="https://raw.githubusercontent.com/engrave-music/.github/main/assets/logo/engrave-music-light-framed.svg"
    />
    <img
      alt="engrave-mcp"
      src="https://raw.githubusercontent.com/engrave-music/.github/main/assets/logo/engrave-music-light-framed.svg"
      width="128"
    />
  </picture>

  <h1>engrave-mcp</h1>

  <p>Native C++23 MCP server giving LLM agents a real music engraving and audio synthesis engine.</p>

  <p>
    <a href="https://github.com/engrave-music/engrave-mcp/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/engrave-music/engrave-mcp/actions/workflows/ci.yml/badge.svg" /></a>
    <a href="LICENSE"><img alt="License: GPL-3.0-only" src="https://img.shields.io/badge/License-GPL--3.0--only-blue.svg" /></a>
    <img alt="C++23" src="https://img.shields.io/badge/C%2B%2B-23-00599C.svg" />
    <img alt="Bazel" src="https://img.shields.io/badge/Build-Bazel-43A047.svg" />
    <img alt="MCP: 2026-07-28 & 2025-11-25" src="https://img.shields.io/badge/MCP-2026--07--28%20%26%202025--11--25-7C3AED.svg" />
    <img alt="Platform: Windows | Linux" src="https://img.shields.io/badge/Platform-Windows%20%7C%20Linux-555555.svg" />
  </p>

  <p>
    <strong>English</strong> · <a href="README.zh-CN.md">简体中文</a>
  </p>
</div>

`engrave-mcp` is a native C++ MCP server that gives LLM agents a real music
engraving engine: create, inspect, edit, render and export scores over stdio
JSON-RPC.

The engine is **engrave**, a pinned hard fork of the MuseScore 5.0 core
([github.com/engrave-music/engrave](https://github.com/engrave-music/engrave), consumed as
`vendor/engrave`). It is compiled directly into the server as a standalone native
C++ binary with no Node.js, WebAssembly, or desktop MuseScore dependency at runtime.

The goal is interop, not legacy compatibility: an agent-made score must open and remain
editable in MuseScore, and a MuseScore score must open and remain editable by
the agent. The reader accepts MuseScore format 4.60 up to 5.00 and rejects versions
above 5.00 or prior to 4.60. MSCZ and MusicXML inputs with embedded images are rejected.
The default MSCZ writer emits 5.00 format; a bounded 4.70 writer targeting MuseScore 4.7.0–4.7.6
is available for MuseScore 4.x interop where the score stays inside its documented subset.

## What it can do

- Speak MCP over stdio JSON-RPC in both modern stateless mode (`2026-07-28`) and
  legacy session mode (`2025-11-25` / `2025-06-18`).
- Open MSCZ/MSCX, MusicXML/MXL, MIDI, Guitar Pro (GP1–GP7/GPX/PTB) and MNX.
- Create a score from a template or instrument list, with an initial key, meter, tempo and bar count.
- Read notation with `score_read_music`. Use `score_query` for source data without
  layout and `score_layout` for geometry and checkpoint comparisons.
- Mix musical edits, property overrides and style changes in one `score_edit`
  batch. Its 31 operations resolve references as each operation runs. Batches
  are atomic by default. Set `atomic: false` for prefix commits or `include_ids: true`
  to receive IDs alongside counts. Named checkpoints (`score_checkpoint`) support
  save, restore, drop and list.
- Bars, staves, voices, parts, notes and pages count from 1; only positions in
  a request (`ops[i]`, `from_op`, `item`) count from 0.
- Export score files, PDF/PNG/SVG vector and raster pages, synthesized audio
  (WAV/FLAC/Opus/MP3) and layout position data directly from the **live**
  in-memory document, with durable publication.
- Hot-load fonts and replace SoundFonts at runtime (`runtime_configure`).

## Quick start (Windows)

Prerequisites: Git and [Pixi](https://pixi.sh/) (Bazelisk and the hermetic `xclang` C++23 toolchain are provisioned automatically).

Clone with `--recursive`, or initialize the submodule before installing:

```powershell
git submodule update --init
pixi install --locked
pixi run python scripts/bootstrap.py --soundfont
pixi run python scripts/prepare.py
pwsh -NoProfile -File scripts/build-native.ps1 -Jobs 12
```

Run the protocol smoke test against the build:

```powershell
$env:ENGRAVE_MCP_BINARY   = "$PWD/build/release/engrave-mcp.exe"
$env:ENGRAVE_MCP_RESOURCES = "$PWD/.runtime/assets"
$env:ENGRAVE_MCP_SOUNDFONT = "$PWD/.runtime/soundfonts/FluidR3Mono_GM.sf3"
pixi run python tests/integration/test_mcp_smoke.py
```

To run the development binary manually, pass resources explicitly; `--soundfont` is optional:

```powershell
build/release/engrave-mcp.exe --resources .runtime/assets `
  --soundfont .runtime/soundfonts/FluidR3Mono_GM.sf3
```

A packaged build finds its sibling `assets/` directory automatically:

- **Development builds**: Use `scripts/bbuild.py --profile <release|dist|debug|releasedbg|asan|tsan> -j 12 build engrave_mcp` (stages to `build/<profile>` with shared Bazel caches in `build/.bazel_repo_cache` and `build/.bazel_disk_cache`; `tsan` is Linux/macOS only). Non-sanitizer profiles link with `-nostdlib++ --unwindlib=none` plus `@engrave//:cxxabi_shim` (zero `libc++`/`libunwind` runtime dependencies; `--config=asan` uses prebuilt `asan/libc++.a` + `libunwind` and `--config=tsan` uses `libclang_rt.tsan*` + `libunwind`). Reserve `scripts/build-native.ps1` / `scripts/build-native.sh` for clean builds at the pinned engine (they reset `vendor/engrave` via `git submodule update --init`).
- **Acceptance lanes**: Use `tests/run_lanes.py` (builds needed targets automatically; `--no-build` skips building, `--profile` selects `build/<profile>`, `--list-lanes` prints the schedule) with `--output` under `notes/runs/<name>`.

## Tools

| Tool                | What it does                                                                                                                                                                                                            |
| ------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `score_open`        | Open from `path` or base64 `data` (+ `format`, `filename_hint`, `strict_ids`).                                                                                                                                          |
| `score_create`      | Choose `template_id` or `template_path`. Optional `parts` replaces the template instruments. Set `title`, `subtitle`, `composer`, `lyricist`, `key`, `meter`, `tempo`, `measures`.                                      |
| `score_close`       | Close a document, release its checkpoints, and free its memory.                                                                                                                                                         |
| `score_outline`     | Title/metadata, parts, measures, signatures, page count, saved `checkpoints`, revision.                                                                                                                                 |
| `score_query`       | Read `elements`, `properties`, `audio_mix` (includes tracks) or source-only `lint` without layout.                                                                                                                      |
| `score_layout`      | Read `pages` with page count and systems, `boxes` with 1-based pages, geometry and source `lint`, or `drift` against a named `checkpoint`.                                                                              |
| `score_read_music`  | Read `text`, `events` or `both` from `measure`, optionally filtering by `count`, `staves`, `voices`, `excerpt` and `include_ids`.                                                                                       |
| `score_edit`        | Apply up to 1,024 musical and DOM operations together (`add_spanner` accepts an onset ref or 1-based bar-end integer for `end`; property targets include authored sub-elements `{owner, role, ordinal?, subordinal?}`). |
| `score_export`      | Export `format` (`mscz`, `pdf`, `png`, `svg`, `wav`, `flac`, `opus`, `mp3`, positions, etc.) to `path` (audio `bit_depth`: `"float32"`, `"16"`, `"24"`, `"32"`).                                                        |
| `runtime_info`      | Inspect capabilities, limits, open `documents` (with their saved `checkpoints`), assets, and catalogs (`scope`: `overview`, `templates`, `instruments`, `types`, `type`, `styles`, `ops`).                              |
| `score_checkpoint`  | Save, restore, drop or list named in-memory snapshots (`action`: `save`, `restore`, `drop`, `list`). Restoring clears a poisoned document and advances revision.                                                        |
| `runtime_configure` | Hot-load a font (`add_font`) and/or replace the ordered `soundfonts` list at runtime.                                                                                                                                   |

Every successful result carries `ok: true`. Failures carry
`ok: false` and `error: {code, message, ...}` and set the MCP `isError` flag.
The generated tool schema lives in [engrave_mcp/tools.json](engrave_mcp/tools.json).

### Reading and editing a score

Pass the last revision as `expected_revision` (decimal string, matching the revision
returned by responses). Optional arguments accept `null` as omitted. Whole-note
fractions are strings such as `"0"`, `"1/4"` and `"3/8"`.

Omit `count` to fill the 32 KiB notation budget on bar boundaries. Resume with
`measure` set to the returned `next_measure`. With `format: "events"`, the text
is a one-line range summary and the events appear in `structuredContent`.
Use the same `query` filter for source elements and layout boxes. Both query
tools are read-only. Drift always compares against the specified checkpoint.

A `write_phrase` lane's `measure` and a `set_mix` track's `part` accept a live
number, an EID or `{from_op, item}`. For example, these operations write into
a new bar, add two lyric syllables and style a dynamic in one transaction.

```json
{
  "ops": [
    { "op": "insert_measures", "before": 1, "count": 1 },
    {
      "op": "write_phrase",
      "lanes": [
        { "measure": { "from_op": 0, "item": 0 }, "content": "C4 D4 E4 F4 |" }
      ]
    },
    { "op": "add_lyrics", "at": { "measure": 1 }, "text": "Hel-lo _" },
    {
      "op": "add_mark",
      "type": "dynamic",
      "at": { "measure": 1 },
      "value": "mf",
      "set": { "placement": "below" }
    },
    { "op": "set_score_info", "title": "Moon & Stars" }
  ]
}
```

Add the document handle to the example before calling `score_edit`. Use `add_lyrics`
for lyrics and `add_mark` for other markings (`dynamic`, `articulation`, `ornament`,
`slur`, `hairpin`, `text_line`, etc.; call `runtime_info` with `scope: "ops"` and
`op: "add_mark"` for full per-kind fields and token enums). Use `custom_text` (omitting
`value`) for a custom dynamic. Both `add_mark` and `set_tempo` accept inline `set`
fields for placement, offset, color and visibility, and `add_spanner` accepts an onset
ref or a 1-based bar number (meaning bar end) for `end`. Use `set_score_info` for plain
Unicode metadata.

The following calls illustrate the arguments and returned `structuredContent`.

```json
{"method":"tools/call","params":{"name":"score_create",
  "arguments":{"template_id":"Treble_Clef","title":"Prelude"}}}
{"ok":true,"document":"doc-807a1e3391c253a993f2c46ac95aedb4-1","revision":"1","outline":{"...":"..."},"diagnostics":[]}
```

```json
{"method":"tools/call","params":{"name":"score_export",
  "arguments":{"document":"doc-807a1e3391c253a993f2c46ac95aedb4-1",
    "format":"pdf","path":"C:/Scores/prelude.pdf"}}}
{"ok":true,"source_revision":"1",
 "artifacts":[{"path":"C:/Scores/prelude.pdf","mime":"application/pdf","size":48213}]}
```

## Client configuration

After packaging (for example to `artifacts/windows-next`), register the server
in your MCP client configuration using an absolute path. A packaged bundle
automatically discovers its sibling `assets/` directory, and auto-loads
`soundfonts/FluidR3Mono_GM.sf3` when that SoundFont was packaged alongside it
(pass `--soundfont` or call `runtime_configure` for packages without it or to
select another SoundFont):

```json
{
  "mcpServers": {
    "engrave-mcp": {
      "command": "C:/path/to/engrave-mcp/artifacts/windows-next/engrave-mcp.exe"
    }
  }
}
```

On Windows 10/11, packaged binaries link all third-party C/C++ libraries and the C++ runtime statically, importing only built-in Windows system and Universal CRT DLLs (no Visual C++ Redistributable installation required).

## Architecture overview

- **One engine, one DOM owner thread, plus a background audio lane.** Score DOM
  operations are serialized on a dedicated owner thread (up to 16 concurrent open documents;
  concurrent editing of one document is not supported by design). After owner-thread setup,
  audio exports synthesize and encode on a dedicated serialized background audio lane so
  queries, edits, and `score_close` proceed concurrently; internal DOM-free worker pools
  parallelize per-track synthesis, audio encoding, and multi-page PNG encoding.
- **Direct in-memory export.** Exports execute directly against the in-memory document,
  avoiding save-and-reopen layout reflow and minimizing export latency.
- **Durable publication.** Output is written to a private staging directory,
  flushed to disk, and atomically renamed into place. Multi-file exports are atomic per file;
  errors report which files were already published.
- **Cooperative cancellation and watchdog.** Long operations poll a cancellation
  flag. Before publication starts, cancellation publishes nothing. Once publication begins,
  late cancellation can still finish successfully or report already-published files. If a cancelled
  live export remains blocked, a watchdog timer (5 seconds) waits for the publication gate held through
  synchronous report delivery (deferred indefinitely if stdout is unread), then exits 70 rather than killing threads.
- **Explicit quotas.** 4 MiB request line, 64 in-flight calls, 16 MiB response cap,
  1 GiB export file budget, 8 MiB decoded input limit (64 MiB for uncompressed `.mscx`/`.musicxml`/`.xml` file paths),
  and up to 16 open documents.

## Scope and non-goals

Supported: ordinary single-user local filesystems on Windows and Linux, ordinary
inherited permissions, the documented path syntax, and scores from MuseScore 4.6
onward.

Explicit non-goals: MuseScore 1.x–4.5 readers, full MuseScore desktop feature parity,
in-server filesystem sandboxing or deprecated MCP `roots` enforcement (workspace
isolation is owned by host-side OS sandboxes and client tool approvals),
complex/protected DACLs and ACL merging, SMB network share authentication, device namespaces
and extended-length paths, cross-volume or multi-file transactional publication,
and interactive/streaming playback.

## Repository layout

```
engrave_mcp/     MCP transport, tool registry, JSON codecs, live export, publication
vendor/engrave/  pinned engrave engine (submodule, pinned by commit)
licenses/        third-party and runtime license notices bundled by the packagers
MODULE.bazel     Bzlmod dependencies and hermetic xclang toolchain
BUILD.bazel      host targets; consumes @engrave from vendor/engrave
clice.toml       shared host/engine editor, formatting and lint configuration
scripts/         bootstrap, Bazel build wrapper, packaging dev tools
tests/           acceptance lane runner, integration tests, support, benchmarks, test data
```

## Documentation

- [中文说明](README.zh-CN.md)
