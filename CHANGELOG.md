# Changelog

All notable changes to `engrave-mcp` are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and
this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.1.0] - 2026-12-18

Initial public preview release of `engrave-mcp`.

### Added

- **Native C++23 MCP server (`engrave-mcp`)**: standalone binary with no
  Node.js, WebAssembly, or desktop MuseScore runtime dependency, speaking MCP
  over stdio JSON-RPC in modern stateless mode (`2026-07-28`) and legacy
  session mode (`2025-11-25` / `2025-06-18`).
- **Nine-tool MCP surface** (tool revision `5`, schema in
  [engrave_mcp/tools.json](engrave_mcp/tools.json)):
  - `score_open` and `score_create`: open MSCZ/MSCX (MuseScore 4.60–5.00),
    MusicXML/MXL, MIDI, Guitar Pro (GP1–GP7/GPX/PTB), and MNX from file paths
    or inline base64, or create scores from templates/instruments with key
    signatures, pickup measures, meter, tempo, and metadata.
  - `score_read`: read notation (`music` with `concert`/`written`/`both` pitch
    modes and bounded pagination), `outline`, `elements`, `properties`,
    `audio_mix`, and `styles`.
  - `score_layout`: query `pages`, element geometry `boxes` (`1/1200 in`),
    unified source + geometry `lint`, and named-checkpoint layout `drift`.
  - `score_edit`: atomic transactional editing with 28 operations
    (`write_phrase`, `add_lyrics`, `add_mark`, `set_tempo`, `set_key`,
    `set_mix`, `generate_excerpts`, `add_spanner`, property and style edits,
    and more) plus optional prefix commits (`atomic: false`).
  - `score_checkpoint`: in-memory named snapshots (`save`, `restore`, `drop`,
    `list`) with poison recovery.
  - `score_export`: direct in-memory single or batch (`outputs[]`) export to
    MSCZ/MSCX (4.70 default via bounded interop writer, or explicit 5.00),
    MusicXML/MXL, MIDI, PDF, PNG, SVG, synthesized audio (WAV, FLAC, Opus, MP3),
    and layout position JSON with durable atomic publication.
  - `score_close`: release open documents and their checkpoints.
  - `runtime`: inspect runtime catalogs, limits, and operation schemas, or
    hot-load text fonts (`add_font`) and replace ordered `soundfonts`.
- **Self-contained release archives** for Windows x86_64 (`.zip`) and Linux
  x86_64 (`.tar.gz`) bundling the stripped binary, `assets/`,
  `soundfonts/FluidR3Mono_GM.sf3` (MIT), and complete third-party license
  notices (`licenses/`), ready to run with zero CLI arguments.
- **Release provenance**: GitHub build provenance attestations for release
  archives.

[0.1.0]: https://github.com/engrave-music/engrave-mcp/releases/tag/v0.1.0
