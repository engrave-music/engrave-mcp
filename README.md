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

## Install (`v0.1.0` Preview)

Prebuilt archives for **Windows x64** and **Linux x64** are published on
[GitHub Releases](https://github.com/engrave-music/engrave-mcp/releases).

Each archive is self-contained and runs with **zero CLI flags**: it bundles the
native `engrave-mcp` binary, sibling `assets/` (notation fonts, templates, and
instrument catalogs), `soundfonts/FluidR3Mono_GM.sf3` (MIT), and `licenses/`.
When started without flags, the server automatically discovers its sibling
`assets/` directory and loads `soundfonts/FluidR3Mono_GM.sf3`.

### Windows x64

1. Download `engrave-mcp-v0.1.0-windows-x86_64.zip` (and optionally `SHA256SUMS.txt`) from
   [GitHub Releases](https://github.com/engrave-music/engrave-mcp/releases).
2. Extract the archive to a permanent folder, for example `C:\Tools\engrave-mcp\`:
   ```powershell
   Expand-Archive -LiteralPath engrave-mcp-v0.1.0-windows-x86_64.zip -DestinationPath C:\Tools\
   ```
3. Verify the binary starts:
   ```powershell
   C:\Tools\engrave-mcp-v0.1.0-windows-x86_64\engrave-mcp.exe --version
   ```

On Windows 10/11, all third-party C/C++ libraries and toolchain runtimes are
statically linked; the binary imports only built-in Windows system and Universal
CRT DLLs (no Visual C++ Redistributable installation required).

### Linux x64

1. Download `engrave-mcp-v0.1.0-linux-x86_64.tar.gz` (and optionally `SHA256SUMS.txt`) from
   [GitHub Releases](https://github.com/engrave-music/engrave-mcp/releases).
2. Extract the archive to a permanent directory, for example `~/.local/share/engrave-mcp/`:
   ```bash
   mkdir -p ~/.local/share/engrave-mcp
   tar -xzf engrave-mcp-v0.1.0-linux-x86_64.tar.gz -C ~/.local/share/engrave-mcp
   ~/.local/share/engrave-mcp/engrave-mcp-v0.1.0-linux-x86_64/engrave-mcp --version
   ```

- **glibc compatibility**: Release builds are compiled with the hermetic `xclang`
  toolchain against its glibc 2.17 sysroot and packaged/validated on **Ubuntu 24.04
  (glibc 2.39+)**. Check `manifest.json` inside the archive for the exact maximum
  required `GLIBC_*` symbol version and packaging host baseline.
- **System & CJK fonts on Linux**: Music notation fonts are bundled in `assets/`.
  For general text, lyrics, and CJK titles on minimal Linux environments, install
  OS font packages (such as `fonts-dejavu-core` or `fonts-noto-cjk`) or register
  additional `.ttf`/`.otf` files at runtime via
  `runtime(scope: "configure", add_font: "/path/to/font.ttf")`.

## MCP Client Setup

Register the extracted executable with an absolute path and **no extra arguments**
(pass `--soundfont /path/to/custom.sf2` only if you want to override the bundled
`FluidR3Mono_GM.sf3`).

### Claude Desktop

Add `engrave` to `claude_desktop_config.json`
(`%APPDATA%\Claude\claude_desktop_config.json` on Windows,
`~/.config/Claude/claude_desktop_config.json` on Linux):

- **Windows**:
  ```json
  {
    "mcpServers": {
      "engrave": {
        "command": "C:/Tools/engrave-mcp-v0.1.0-windows-x86_64/engrave-mcp.exe"
      }
    }
  }
  ```
- **Linux**:
  ```json
  {
    "mcpServers": {
      "engrave": {
        "command": "/home/<user>/.local/share/engrave-mcp/engrave-mcp-v0.1.0-linux-x86_64/engrave-mcp"
      }
    }
  }
  ```

### Claude Code

- **Windows (PowerShell)**:
  ```powershell
  claude mcp add engrave -- C:\Tools\engrave-mcp-v0.1.0-windows-x86_64\engrave-mcp.exe
  ```
- **Linux**:
  ```bash
  claude mcp add engrave -- "$HOME/.local/share/engrave-mcp/engrave-mcp-v0.1.0-linux-x86_64/engrave-mcp"
  ```

### Cursor

Add `engrave` to `<project>/.cursor/mcp.json` (or `~/.cursor/mcp.json` globally):

- **Windows**:
  ```json
  {
    "mcpServers": {
      "engrave": {
        "command": "C:/Tools/engrave-mcp-v0.1.0-windows-x86_64/engrave-mcp.exe"
      }
    }
  }
  ```
- **Linux**:
  ```json
  {
    "mcpServers": {
      "engrave": {
        "command": "/home/<user>/.local/share/engrave-mcp/engrave-mcp-v0.1.0-linux-x86_64/engrave-mcp"
      }
    }
  }
  ```

### Codex

Add an `[mcp_servers.engrave]` entry to `~/.codex/config.toml`:

- **Windows**:
  ```toml
  [mcp_servers.engrave]
  command = "C:/Tools/engrave-mcp-v0.1.0-windows-x86_64/engrave-mcp.exe"
  ```
- **Linux**:
  ```toml
  [mcp_servers.engrave]
  command = "/home/<user>/.local/share/engrave-mcp/engrave-mcp-v0.1.0-linux-x86_64/engrave-mcp"
  ```

## What it can do

- Speak MCP over stdio JSON-RPC in both modern stateless mode (`2026-07-28`) and
  legacy session mode (`2025-11-25` / `2025-06-18`).
- Open MSCZ/MSCX, MusicXML/MXL, MIDI, Guitar Pro (GP1–GP7/GPX/PTB) and MNX.
- Create a score from a template or instrument list, with an initial key (fifths `-7..7` or musical key strings like `"Eb"`, `"F#m"`), meter, tempo, bar count and optional `pickup`.
- Read notation (`music`, with `pitch_mode`: `concert`/`written`/`both`), `outline`, `elements`, `properties`, `audio_mix` and `styles` with `score_read`. Use `score_layout` for `pages`, geometry `boxes`, unified `lint` (`layout: false` for fast source-only lint) and checkpoint `drift`.
- Mix musical edits, property overrides and style changes in one `score_edit`
  batch. Its 28 operations resolve references as each operation runs. Batches
  are atomic by default. Set `atomic: false` for prefix commits or `include_ids: true`
  to receive IDs alongside counts. Named checkpoints (`score_checkpoint`) support
  save, restore, drop and list.
- Physical measures, staves, voices, parts, notes and pages count from 1; printed
  `bar` is 0 (pickup) or 1..N; only positions in a request (`ops[i]`, `from_op`,
  `item`) count from 0.
- Export single or batch (`outputs[]`) score files, PDF/PNG/SVG vector and raster
  pages (directory or single-page `.png`/`.svg`, purging stale `page-*` files),
  synthesized audio (WAV/FLAC/Opus/MP3) and layout position data directly from
  the **live** in-memory document, with durable publication.
- Inspect runtime catalogs and hot-load fonts or replace SoundFonts at runtime (`runtime`).

## Tools

| Tool               | What it does                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                      |
| ------------------ | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `score_open`       | Open from `path` or base64 `data` (+ `format`, `filename_hint`, `strict_ids`).                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                    |
| `score_create`     | Choose `template_id` (default `Treble_Clef`) or `template_path`. Optional `parts` replaces template instruments. Set `title`, `subtitle`, `composer`, `lyricist`, `key` (fifths or `"C"`, `"Eb"`, `"F#m"`), `meter`, `tempo`, `measures`, `pickup`.                                                                                                                                                                                                                                                                                                                               |
| `score_read`       | Read `music` (default; `text`/`events`/`both`, `measure` or printed `bar`, `pitch_mode`: `concert`/`written`/`both`, explicit `truncated`/`next_bar`/`next_measure` pagination), `outline` (`include_ids` optional), `elements`, `properties` (supports 1-based `verse` and `syllabic` tokens on `Lyrics`), `audio_mix` (includes resolved `soundfont`/`bank`/`program`), or `styles`.                                                                                                                                                                                            |
| `score_layout`     | Read `pages` (page count, systems with printed `first_bar`/`last_bar` and physical `first_measure`/`last_measure`), `boxes` (geometry query in `1/1200 in` / `units_per_inch: 1200`, `÷ 4` for 300 DPI PNG, with `visible` and spanner boxes), unified `lint` (`layout: false` for fast source-only lint including `lyric_on_tied_note`; geometry lint includes `lyric_crowding`, `lyric_hyphen_barline_collision`, `tuplet_articulation_collision`, `inter_system_proximity`, with structured `gap_sp`/`threshold_sp`/`page`/`system`), or `drift` against a named `checkpoint`. |
| `score_edit`       | Apply up to 1,024 musical and DOM operations together (`write_phrase` with `replace_tuplets`, `add_lyrics`, `add_mark`, `set_tempo`, `set_key`, `set_mix` including per-track `soundfont`, `generate_excerpts`, `add_spanner`, property/style edits; targets include `{owner, role, ordinal?, subordinal?}`).                                                                                                                                                                                                                                                                     |
| `score_checkpoint` | Save, restore, drop or list named in-memory snapshots (`action`: `save`, `restore`, `drop`, `list`). Restoring clears a poisoned document and advances revision.                                                                                                                                                                                                                                                                                                                                                                                                                  |
| `score_export`     | Write one (`format` + `path` + `options`) or batch `outputs[]` (`mscz`, `pdf`, `png`, `svg`, `wav`, `flac`, `opus`, `mp3`, positions, etc.; `expand_repeats`; WAV/FLAC `bit_depth`: `"float32"`, `"16"`, `"24"`, `"32"`). MIDI export is mix-independent (ignores `set_mix` solo/mute and warns if active).                                                                                                                                                                                                                                                                       |
| `score_close`      | Close a document, release its checkpoints, and free its memory.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                   |
| `runtime`          | Inspect `overview`, `templates`, `instruments`, `types`, `type`, `styles`, `ops` (compact index by default; pass `op` or `include_schemas: true` for full schemas), or `configure` fonts (`add_font`) and ordered `soundfonts` at runtime (passing `add_font`/`soundfonts` implies `configure`).                                                                                                                                                                                                                                                                                  |

Every successful result carries `ok: true`. Failures carry
`ok: false` and `error: {code, message, ...}` and set the MCP `isError` flag.
The generated tool schema lives in [engrave_mcp/tools.json](engrave_mcp/tools.json).

### Reading and editing a score

Pass the last revision as `expected_revision` (decimal string, matching the revision
returned by responses) on `score_edit`, `score_checkpoint`, or `score_export`.
Read-only tools (`score_read`, `score_layout`) do not take `expected_revision`.
Optional arguments accept `null` as omitted. Whole-note fractions are strings
such as `"0"`, `"1/4"` and `"3/8"`.

In `score_read` (`mode: "music"`, the default), every response is bounded by the
32 KiB notation budget on bar boundaries (whether `count` is explicit or
omitted); when truncated, responses set `truncated: true`, include
`next_measure` (1-based physical) plus `next_bar` (printed, whenever
unambiguously addressable via `bar`), and append the pagination cursor to the
text summary. Pass `bar` (`0` for pickup, `1..N` for printed bar numbers) and
`pitch_mode` (`"concert"`, `"written"`, or `"both"`).
With `format: "events"`, the text is a one-line printed-first range summary (with
physical measures in parentheses when shifted by a pickup) and the events appear
in `structuredContent`. Source elements (`score_read(mode: "elements")`) and
layout boxes (`score_layout(mode: "boxes")`, coordinates in `1/1200 in` = `÷ 4`
for 300 DPI PNG, with `visible` and spanner boxes) share the same compact `query`
filter and normalize common element type aliases (such as `"lyric"` → `"Lyrics"`)
case-insensitively. On `Lyrics`, 1-based `verse` aliases engine 0-based `no`, and
`syllabic` accepts and reads back `"single"`, `"begin"`, `"middle"`, `"end"`.

A `write_phrase` lane's `measure` (or `bar`) and a `set_mix` track's `part` accept
a live number, an EID or `{from_op, item}`. For example, these operations write into
a new bar, add two lyric syllables, style a dynamic with a hex color and update
metadata in one transaction.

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
      "set": { "placement": "below", "color": "#1E40AF" }
    },
    { "op": "set_score_info", "title": "Moon & Stars" }
  ]
}
```

Add the document handle to the example before calling `score_edit`. Use `write_phrase`
for notes, chords, rests, tuplets, ties, graces and GM drums (`|` spans bars),
`add_lyrics` for auto-flowing lyrics, and `add_mark` for markings (`at` for point
marks, `start`+`end` for spans; call `runtime` with `scope: "ops"` and
`op: "add_mark"` for the compact `mark_kinds` vocabulary and aliases). Both `set_tempo` and
singleton `add_mark` kinds upsert by default unless `stack: true` is passed, and
both accept inline `set` fields (`placement`, `offset`, `color` as `"#RRGGBB[AA]"`,
`visible`). `set_key` and `score_create` accept fifths `-7..7` or musical key
strings (`"Eb"`, `"F#m"`, `"Dm"`). `generate_excerpts` returns `excerpts_created`
with `{id, name, part}` entries. Configure audio mix defaults and per-track
`soundfont` overrides via `score_edit` (`set_mix`), then export single or batch
`outputs[]` with `score_export` (MIDI export includes all parts regardless of
`set_mix` solo/mute and appends a `MIDI_MIX_IGNORED` advisory warning when
tracks are muted or soloed; audio renders propagate preset/SoundFont fallback
warnings in `export_warnings`). Pass `replace_tuplets: true` on `write_phrase`
to overwrite existing overlapping tuplets directly.

The following calls illustrate the arguments and returned `structuredContent`.

```json
{"method":"tools/call","params":{"name":"score_create",
  "arguments":{"parts":["voice","piano"],"key":"Eb","meter":"4/4","pickup":"1/4","title":"Prelude"}}}
{"ok":true,"document":"doc-807a1e3391c253a993f2c46ac95aedb4-1","revision":"1","outline":{"...":"..."},"diagnostics":[]}
```

```json
{"method":"tools/call","params":{"name":"score_export",
  "arguments":{"document":"doc-807a1e3391c253a993f2c46ac95aedb4-1",
    "outputs":[
      {"format":"pdf","path":"C:/Scores/prelude.pdf"},
      {"format":"svg","path":"C:/Scores/prelude-p1.svg","options":{"first_page":1,"last_page":1}}
    ]}}}
{"ok":true,"source_revision":"1","outputs":["..."],
 "artifacts":[{"path":"C:/Scores/prelude.pdf","mime":"application/pdf","size":48213},{"path":"C:/Scores/prelude-p1.svg","mime":"image/svg+xml","size":19402}]}
```

## Quotas, Limits & Trust Boundary

### Effective Quotas & Limits

| Resource                      | Limit                                                                                 |
| ----------------------------- | ------------------------------------------------------------------------------------- |
| Open documents                | 16 concurrent documents                                                               |
| Checkpoints per document      | 64 MiB total snapshot memory per document                                             |
| Document structure            | 64 parts, 128 staves, 4,096 measures                                                  |
| Edit batch (`score_edit`)     | 1,024 operations and 1,024 measure/frame insertions per batch                         |
| Request line & inline payload | 4 MiB JSON-RPC request line (~3 MiB decoded inline base64 `data` over stdio)          |
| File inputs (`score_open`)    | 8 MiB decoded (64 MiB for uncompressed `.mscx` / `.musicxml` / `.xml` file paths)     |
| Response line & concurrency   | 16 MiB JSON-RPC response line; 64 in-flight calls                                     |
| Export staging & deadline     | 1 GiB single output, 2 GiB batch staging (`outputs[]`), 120 s default export deadline |

### Filesystem Trust Boundary

`engrave-mcp` reads and writes local filesystem paths passed by the MCP client
using the OS permissions of the user running the server. It does **not** enforce
an in-server filesystem sandbox or deprecated MCP `roots`. When processing
untrusted score files or untrusted prompts, isolate the server at the MCP client
(tool approvals) or OS level (container, restricted account, or sandbox). See
[SECURITY.md](SECURITY.md) for the full threat model and vulnerability reporting
process.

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

## Developer / Build from Source

Prerequisites: Git and [Pixi](https://pixi.sh/) (Bazelisk and the hermetic `xclang` C++23 toolchain are provisioned automatically). Native Windows and Linux are supported (no WSL).

Clone with `--recursive`, or initialize the submodule before installing:

### Windows (PowerShell)

```powershell
git submodule update --init
pixi install --locked
pixi run --locked python scripts/bootstrap.py --soundfont
pixi run --locked python scripts/prepare.py
pwsh -NoProfile -File scripts/build-native.ps1 -Jobs 12
```

Run the protocol smoke test against the build:

```powershell
$env:ENGRAVE_MCP_BINARY    = "$PWD/build/release/engrave-mcp.exe"
$env:ENGRAVE_MCP_RESOURCES = "$PWD/.runtime/assets"
$env:ENGRAVE_MCP_SOUNDFONT = "$PWD/.runtime/soundfonts/FluidR3Mono_GM.sf3"
pixi run --locked python tests/integration/test_mcp_smoke.py
```

### Linux (Bash)

```bash
git submodule update --init
pixi install --locked
pixi run --locked python scripts/bootstrap.py --soundfont
pixi run --locked python scripts/prepare.py
bash scripts/build-native.sh -j 12
```

Run the protocol smoke test against the build:

```bash
ENGRAVE_MCP_BINARY="$PWD/build/release/engrave-mcp" \
ENGRAVE_MCP_RESOURCES="$PWD/.runtime/assets" \
ENGRAVE_MCP_SOUNDFONT="$PWD/.runtime/soundfonts/FluidR3Mono_GM.sf3" \
pixi run --locked python tests/integration/test_mcp_smoke.py
```

### Daily Development Workflow

- **Development builds**: Use `scripts/bbuild.py --profile <release|dist|debug|releasedbg|asan|tsan> -j 12 build engrave_mcp` (stages to `build/<profile>` with shared Bazel caches in `build/.bazel_repo_cache` and `build/.bazel_disk_cache`; `tsan` is Linux/macOS only). Non-sanitizer profiles link with `-nostdlib++ --unwindlib=none` plus `@engrave//:cxxabi_shim` (zero `libc++`/`libunwind` runtime dependencies). Reserve `scripts/build-native.ps1` / `scripts/build-native.sh` for clean builds at the pinned engine (they reset `vendor/engrave` via `git submodule update --init`).
- **Running a dev binary manually**: Pass `--resources .runtime/assets` explicitly (`--soundfont .runtime/soundfonts/FluidR3Mono_GM.sf3` is optional).
- **Acceptance lanes**: Use `tests/run_lanes.py` (builds needed targets automatically; `--no-build` skips building, `--profile` selects `build/<profile>`, `--list-lanes` prints the schedule) with `--output` under `notes/runs/<name>`.
- See [CONTRIBUTING.md](CONTRIBUTING.md) for formatting, linting, schema generation, and PR guidelines.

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

## Documentation & Legal

- [中文说明](README.zh-CN.md)
- [Changelog](CHANGELOG.md)
- [Contributing](CONTRIBUTING.md)
- [Security Policy](SECURITY.md)
- [License (GPL-3.0-only)](LICENSE) · [Notice](NOTICE) · [Third-Party Notices](licenses/README.md)
