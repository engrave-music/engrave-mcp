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

  <p>Native music engraving and audio synthesis for AI agents.</p>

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

We forked and heavily refactored MuseScore into a lightweight, high-performance engraving engine, [Engrave](https://github.com/engrave-music/engrave), and built `engrave-mcp` on top of it so LLM agents can directly create, edit, inspect, render, and synthesize sheet music.

## Highlights

- **Professional engraving inherited from MuseScore**: Retains MuseScore's core engraving capabilities—complex score layout, multi-voice notation, and rich musical symbols—with two-way compatibility for MuseScore files.
- **Closed-loop agent workflow**: Apply atomic batch edits using a compact phrase syntax (`write_phrase`), snapshot and roll back with in-memory checkpoints, run built-in engraving collision lint, and render PNG/SVG/PDF pages for visual self-checks.
- **Built-in audio synthesis & mixing**: Powered by FluidSynth and Muse Reverb DSP, supporting per-track volume, pan, mute, and solo, plus runtime switching of custom SoundFonts (`.sf2`/`.sf3`) and fonts (`.ttf`/`.otf`).
- **Full MCP support**: Compatible with both stateless (`2026-07-28`) and session (`2025-11-25` / `2025-06-18`) stdio MCP modes.
- **Rewritten native architecture**: Built with [xclang](https://github.com/clice-io/xclang) and our own modular foundation library [loia](https://github.com/engrave-music/loia) with zero STL dependency. Fully modularized in C++23 with Qt, exceptions, and RTTI stripped out for smaller binaries, faster builds, and higher performance.

## Supported Formats

| Direction  | Formats                                                                                                                                 |
| ---------- | --------------------------------------------------------------------------------------------------------------------------------------- |
| **Import** | MuseScore (`.mscz` / `.mscx`, 4.60+), MusicXML / MXL, MIDI, Guitar Pro (GP1–GP7, GPX, PTB), W3C MNX                                     |
| **Export** | MuseScore (`.mscz` / `.mscx`), MusicXML / MXL, MIDI, PDF, PNG (36–1200 DPI), SVG, Audio (WAV, FLAC, Opus, MP3), Layout Positions (JSON) |

> [!NOTE]
> MuseScore files older than 4.60, as well as MSCZ/MusicXML inputs with embedded images, are rejected.

## Install

Prebuilt archives for **Windows x64** and **Linux x64** are published on [GitHub Releases](https://github.com/engrave-music/engrave-mcp/releases). _(macOS is not supported yet since we don't have a Mac for development/testing—contributions from macOS developers are welcome!)_

Each archive bundles a default SoundFont and notation assets, ready to run out of the box with **zero CLI flags**.

### Windows x64

1. Download the Windows archive (`engrave-mcp-<version>-windows-x86_64.zip`) from [GitHub Releases](https://github.com/engrave-music/engrave-mcp/releases).
2. Extract it to a permanent folder, for example `C:\Tools\`:
   ```powershell
   Expand-Archive -LiteralPath engrave-mcp-<version>-windows-x86_64.zip -DestinationPath C:\Tools\
   ```
3. Verify the binary:
   ```powershell
   C:\Tools\engrave-mcp-<version>-windows-x86_64\engrave-mcp.exe --version
   ```

All third-party C/C++ libraries and toolchain runtimes are statically linked; on Windows 10/11 only built-in Windows system and Universal CRT DLLs are required (no Visual C++ Redistributable needed).

### Linux x64

1. Download the Linux archive (`engrave-mcp-<version>-linux-x86_64.tar.gz`) from [GitHub Releases](https://github.com/engrave-music/engrave-mcp/releases).
2. Extract it to a permanent directory, for example `~/.local/share/engrave-mcp/`:
   ```bash
   mkdir -p ~/.local/share/engrave-mcp
   tar -xzf engrave-mcp-<version>-linux-x86_64.tar.gz -C ~/.local/share/engrave-mcp
   ~/.local/share/engrave-mcp/engrave-mcp-<version>-linux-x86_64/engrave-mcp --version
   ```

- **glibc compatibility**: Built with the hermetic `xclang` toolchain against a glibc 2.17 sysroot and validated on Ubuntu 24.04 (glibc 2.39+). See `manifest.json` inside the archive for the exact `GLIBC_*` symbol baseline.
- **System & CJK fonts**: Music notation fonts are bundled in `assets/`. For lyrics and CJK titles on minimal Linux systems, install OS font packages (e.g., `fonts-dejavu-core`, `fonts-noto-cjk`), or let the agent load `.ttf`/`.otf` fonts at runtime.

## MCP Client Setup

Register the executable by absolute path with **no extra arguments**.

<details>
<summary><strong>Claude Desktop</strong></summary>

Add `engrave` to `%APPDATA%\Claude\claude_desktop_config.json` (Windows):

```json
{
  "mcpServers": {
    "engrave": {
      "command": "C:/Tools/engrave-mcp-<version>-windows-x86_64/engrave-mcp.exe"
    }
  }
}
```

</details>

<details>
<summary><strong>Claude Code</strong></summary>

- **Windows (PowerShell)**:
  ```powershell
  claude mcp add engrave -- C:\Tools\engrave-mcp-<version>-windows-x86_64\engrave-mcp.exe
  ```
- **Linux**:
  ```bash
  claude mcp add engrave -- "$HOME/.local/share/engrave-mcp/engrave-mcp-<version>-linux-x86_64/engrave-mcp"
  ```

</details>

<details>
<summary><strong>Cursor</strong></summary>

Add `engrave` to `<project>/.cursor/mcp.json` (or `~/.cursor/mcp.json` globally):

- **Windows**:
  ```json
  {
    "mcpServers": {
      "engrave": {
        "command": "C:/Tools/engrave-mcp-<version>-windows-x86_64/engrave-mcp.exe"
      }
    }
  }
  ```
- **Linux**:
  ```json
  {
    "mcpServers": {
      "engrave": {
        "command": "/home/<user>/.local/share/engrave-mcp/engrave-mcp-<version>-linux-x86_64/engrave-mcp"
      }
    }
  }
  ```

</details>

<details>
<summary><strong>Codex</strong></summary>

Add `[mcp_servers.engrave]` to `~/.codex/config.toml`:

- **Windows**:
  ```toml
  [mcp_servers.engrave]
  command = "C:/Tools/engrave-mcp-<version>-windows-x86_64/engrave-mcp.exe"
  ```
- **Linux**:
  ```toml
  [mcp_servers.engrave]
  command = "/home/<user>/.local/share/engrave-mcp/engrave-mcp-<version>-linux-x86_64/engrave-mcp"
  ```

</details>

## MCP Tools

`engrave-mcp` provides the following tools:

| Tool               | Purpose                                                                                                                           |
| ------------------ | --------------------------------------------------------------------------------------------------------------------------------- |
| `score_open`       | Open a score from a local path or inline base64 payload.                                                                          |
| `score_create`     | Create a new score from a template or instrument list with initial key, meter, tempo, measures, and optional pickup.              |
| `score_read`       | Read notation (`music` in concert/written/both pitch), `outline`, `elements`, `properties`, `audio_mix`, or `styles`.             |
| `score_layout`     | Inspect `pages`/systems, element geometry `boxes`, unified source + engraving collision `lint`, or layout `drift` vs. checkpoint. |
| `score_edit`       | Apply musical, layout, property, style, and mix edits atomically in a single transaction.                                         |
| `score_checkpoint` | Save, restore, drop, or list named in-memory snapshots for safe experimentation and rollback.                                     |
| `score_export`     | Export one or multiple (`outputs[]`) score files, PDF/PNG/SVG pages, synthesized audio, or position JSON directly from memory.    |
| `score_close`      | Close a document, release its checkpoints, and free its memory.                                                                   |
| `runtime`          | Inspect templates, instruments, types, styles, and edit op schemas, or hot-load fonts and SoundFonts at runtime.                  |

The full machine-readable schema is generated at [engrave_mcp/tools.json](engrave_mcp/tools.json).

## Build from Source

Prerequisites: Git and [Pixi](https://pixi.sh/) (Bazelisk and the hermetic Clang 23 `xclang` toolchain are provisioned automatically). Supports Windows and Linux.

### Windows (PowerShell)

```powershell
git submodule update --init
pixi install --locked
pixi run --locked python scripts/bootstrap.py --soundfont
pixi run --locked python scripts/prepare.py
pwsh -NoProfile -File scripts/build-native.ps1 -Jobs 12
```

Run the smoke test to verify the build:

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

Run the smoke test to verify the build:

```bash
ENGRAVE_MCP_BINARY="$PWD/build/release/engrave-mcp" \
ENGRAVE_MCP_RESOURCES="$PWD/.runtime/assets" \
ENGRAVE_MCP_SOUNDFONT="$PWD/.runtime/soundfonts/FluidR3Mono_GM.sf3" \
pixi run --locked python tests/integration/test_mcp_smoke.py
```

For daily development builds (`scripts/bbuild.py`), acceptance lanes (`tests/run_lanes.py`), formatting, linting, and regenerating `engrave_mcp/tools.json`, see [CONTRIBUTING.md](CONTRIBUTING.md).

## Documentation & License

- [简体中文](README.zh-CN.md)
- [Changelog](CHANGELOG.md)
- [Contributing](CONTRIBUTING.md)
- [Security Policy](SECURITY.md)
- [License (GPL-3.0-only)](LICENSE) · [Notice](NOTICE) · [Third-Party Notices](licenses/README.md)
