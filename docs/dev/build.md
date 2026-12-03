# Build and Test

The host and engine are built with **Bazel** (pinned in `.bazelversion`) and a
hermetic Clang 23 / bundled `libc++` / `compiler-rt` / `lld` (**xclang**) C++23
toolchain on both Windows (targeting the MSVC ABI via
`@xclang//platforms:x86_64-pc-windows-msvc`) and Linux (glibc sysroot via
`x86_64-unknown-linux-gnu`). **Neither MSVC STL nor GCC `libstdc++` is used
anywhere** — do not analyze or probe code against system MSVC STL or `libstdc++`
headers (always use Bazel's hermetic `xclang` configuration). Across both host
and engine, we are actively migrating away from `libc++` to our own zero-STL
`loia` library (`@loia`, `<loia/...>`).
Third-party C/C++ modules and `xclang` are resolved via Bzlmod from
`https://raw.githubusercontent.com/engrave-music/bazel-registry/main` ahead of
the Bazel Central Registry (`https://bcr.bazel.build/`), configured in
`bazel/engrave_mcp.bazelrc` and `vendor/engrave/bazel/engrave.bazelrc`.
**Pixi** provides `bazelisk`, Python/lint tools, and test font fixtures
(`font-ttf-ubuntu`). All third-party C/C++ libraries (`cairo`, `freetype`,
`zlib`, `libpng`, `pixman`, `fluidsynth`, `stb_vorbis`, `loia`, etc.) are built
statically via Bzlmod. The engine build lives in
`vendor/engrave` (`MODULE.bazel`, `BUILD.bazel`) and is consumed by the host's
`MODULE.bazel` via `local_path_override`.

## Prerequisites

Windows:

- Git and [Pixi](https://pixi.sh/).
- Optional: Windows SDK (`mt.exe`) when running the `windows_manifest`
  acceptance lane. No Visual Studio installation is required to compile, link,
  or package `engrave-mcp`.

Linux (validated on Ubuntu 24.04.5 x86_64):

- Git and Pixi (`bazel` / `bazelisk` via Pixi).
- WSL is not supported.

JSON & numeric conversion: both host and engine use **`<loia/json.h>`**,
**`<loia/json_reflect.h>`**, and **`<loia/charconv.h>`** (`loia::Json`,
`loia::JsonRef`, `loia::JsonReader`, `loia::JsonWriter`, Clang 23 struct
reflection via `<loia/reflect.h>`, and `loia::from_chars` / `loia::to_chars` /
`loia::append_chars` with bundled `vitaut/zmij` shortest round-trip float
formatting from `@loia` in `MODULE.bazel`) for typed struct serde, pull
parsing, streaming serialization, UTF-8 repair, numeric parsing/formatting, and
the 32-byte JSON DOM.

## Initial Checkout and Setup

Clone with `--recursive`, or initialize the submodule before running
`pixi install` (which installs `vendor/engrave` in editable mode):

```powershell
git submodule update --init
pixi install --locked
pixi run python scripts/bootstrap.py --soundfont
pixi run python scripts/prepare.py
```

- `scripts/bootstrap.py` verifies the submodule status and downloads the base
  SoundFont (`FluidR3Mono_GM.sf3`).
- `scripts/prepare.py` verifies a clean, pinned `vendor/engrave` checkout
  (refusing a modified engine) and stages its asset manifest from committed Git
  blobs into `.runtime/assets`.
- `scripts/check_build_inputs.py` verifies `.bazelversion`, shared `MODULE.bazel`
  dependency pins (including `xclang`), `xclang.windows_sdk(accept_license = True)`,
  and the `engrave-music/bazel-registry` / `x86_64-pc-windows-msvc` /
  `--@harfbuzz//:freetype=@freetype` `.bazelrc` settings between the host and
  `vendor/engrave`.

## Development Builds

Use `scripts/bbuild.py` (or `pixi run build`) across `release`, `dist`, `debug`,
`releasedbg`, `asan`, and `tsan` profiles. Outputs are staged to `build/<profile>`,
external archives are cached in `build/.bazel_repo_cache`, and Bazel action
outputs (including relocatable Clang binary precompiled headers) are shared
across builds in `build/.bazel_disk_cache` (bounded to 20 GiB via Bazel idle
GC, or pruned on demand with `scripts/bbuild.py --max-disk-cache-mb <MiB> --shutdown prune-cache`).
`--build-directory` overrides the staged output path, and `--no-pch` disables
precompiled headers.

```powershell
pixi run --locked python scripts/bbuild.py --profile release -j 12 build engrave_mcp engrave_mcp_test host_api_test registry_dump registry_check
pixi run --locked python scripts/bbuild.py --profile debug -j 12 build engrave_mcp
pixi run --locked python scripts/bbuild.py --profile release compdb
pixi run --locked python scripts/bbuild.py --profile asan -j 12 build engrave_mcp
```

The `release` profile uses xclang's `-O2`, LLD section garbage collection, and
safe identical code folding on Windows and Linux. It keeps ordinary
development builds free of link-time optimization.

On x86-64, host targets and `@loia` enable an additive x86-64-v2 / SSE4.2 ISA
baseline via `ARCH_COPTS` (`-msse4.2 -mpopcnt -mcx16 -msahf` in root
`BUILD.bazel` and `@loia`'s `BUILD.bazel`; standalone `vendor/engrave` targets
do not set `ARCH_COPTS`). Using additive `-m*` flags rather than
`-march=x86-64-v2` lets user `--copt=-march=...` overrides take effect; pass
`--config=avx2` (configured in `bazel/engrave_mcp.bazelrc` as
`--copt=-march=x86-64-v3`) to build root workspace targets for AVX2 / x86-64-v3
hosts.

The `dist` profile extends `release` with ThinLTO (`-flto=thin` and
`--features=thinlto_cache`) for release binaries and `.github/workflows/release.yml`
distribution packages.

The `releasedbg` profile builds `-O2` with debug symbols; on Windows,
`bazel/engrave_mcp.bazelrc` and `vendor/engrave/bazel/engrave.bazelrc` enable
`--features=generate_pdb_file`, and `scripts/bbuild.py` requests the `pdb_file`
output group (`staged_binary_group` in `vendor/engrave/bazel/defs.bzl`) so
`.pdb` files stage next to `.exe` outputs in `build/releasedbg/` and
`build/debug/`.

The `asan` profile compiles with `-c fastbuild --strip=never -O1 -gline-tables-only`
(keeping assertions enabled and `file:line` sanitizer stack traces without full
DWARF type bloat) and enables AddressSanitizer (ASan) and fatal
UndefinedBehaviorSanitizer (UBSan) on Linux and Windows x86-64 via xclang's
`--features=asan --features=ubsan`. ASan enables LeakSanitizer (LSan) on
Linux x86-64. Windows x86-64 has no LSan support and passes
`-mllvm -asan-stack-dynamic-alloca=0` to keep Win64 `.xdata` unwind info intact
on throws inside `catch$` funclets. Only the third-party LAME and libFLAC C
codec targets disable UBSan; they retain ASan instrumentation.

The `tsan` profile compiles with `-c fastbuild --strip=never -O1 -gline-tables-only`
and enables ThreadSanitizer (`--features=tsan`) to verify parallel audio synthesis,
async encoding, the background audio lane, and multi-page PNG encoding.
It is mutually exclusive with `asan` and supported on glibc Linux (and macOS)
xclang targets only; Windows targets reject `--features=tsan`.

With no target arguments, `bbuild.py build` builds `all_binaries` (all host
binaries plus `@engrave//:engine_tests`). `registry_check` builds
`registry_dump` and `registry_test` and runs
`tests/integration/test_tool_schema.py` against `engrave_mcp/tools.json`.

### Persistent Bazel JVM for Agent Sessions (`bazel_server_mcp.py`)

On Windows, agent command runners typically execute each shell call inside a Job
Object with `KILL_ON_JOB_CLOSE`, which terminates any Bazel JVM spawned inside
that call. `scripts/bazel_server_mcp.py` (and
`vendor/engrave/tools/bazel_server_mcp.py` for standalone engine checkouts) is a
zero-dependency stdio MCP server exposing `bazel_server_start` and
`bazel_server_status` over a configurable project map (defaulting to `host` +
`engine`, extensible via `--project NAME=PATH` or `--config projects.json`).
Passing `--warm host` warms the Bazel JVM in the background immediately on IDE
startup and re-warms it automatically if Bazel ever exits after its idle timeout
(`--keepalive-secs`, default 60s). Because the IDE/agent host keeps the MCP
process alive outside per-command Job Objects, subsequent `scripts/bbuild.py`,
`tests/run_lanes.py`, `tests/engine_gate.py`, and `bazelisk` commands
automatically connect to the same warm Bazel JVM even if the agent never invokes
an MCP tool:

```json
{
  "mcpServers": {
    "bazel-server": {
      "command": "C:/path/to/engrave-mcp/.pixi/envs/default/python.exe",
      "args": [
        "C:/path/to/engrave-mcp/scripts/bazel_server_mcp.py",
        "--warm",
        "host"
      ]
    }
  }
}
```

### Precompiled Headers vs. C++23 Modules

Both the engine (`vendor/engrave/bazel/pch/engraving_pch.h`) and Ring 2 host
(`bazel/pch/host_pch.h`) use relocatable Clang binary PCH. `bazel/pch/host_pch.h`
contains only `@loia` (`<loia/loia.h>`, which transitively includes
`<loia/path.h>`, `<loia/fs.h>`, `<loia/env.h>`, `<loia/io.h>`, and
`<loia/io_error.h>`) plus minimal C/exception headers (`<cstddef>`, `<cstdint>`,
`<cstring>`, `<initializer_list>`, `<stdexcept>`, without `<cstdio>` or
`<cstdlib>`), so edits to host headers never invalidate it;
`vendor/engrave/bazel/pch/engraving_pch.h` also precompiles core
`muse/framework/global/` headers and depends on `:engraving_headers`.
The engine's PCH rule passes `-Xclang -relocatable-pch` and
`-Xclang -isysroot -Xclang .`. Consumers use the same sysroot so
Clang resolves cached input paths relative to the current Bazel execroot.
PCH is enabled by default in local and CI builds (pass `--no-pch` / `--@engrave//bazel:pch=false` to disable).

A historical module-first C++23 prototype (`export module music.json` / `music.registry`
with `import std;` via `@xclang//bazel:std` and zero consumer `#include`s) was
benchmarked against raw headers and `host_pch` on the pre-`@loia` 5-TU Glaze-heavy
`tool_registry` + `registry_dump` + `registry_test` slice (`-c opt`, warm Bazel
server, `xclang 23.1.5.2`):

| Metric                                 | Raw headers        | C++23 modules (`import std;`) | Clang binary PCH (`host_pch`) |
| -------------------------------------- | ------------------ | ----------------------------- | ----------------------------- |
| Windows clean 5-TU                     | 16.61s (CP 13.80s) | 20.18s (CP 17.45s)            | **12.18s (CP 9.20s)**         |
| Windows 1-TU inc (`schema_defs.cpp`)   | 14.15s (CP 11.66s) | 10.56s (CP 8.09s)             | **10.51s (CP 7.69s)**         |
| Windows 1-TU inc (`registry_test.cpp`) | 7.63s (CP 5.22s)   | 5.45s (CP 3.03s)              | **4.51s (CP 1.73s)**          |
| Linux clean 5-TU                       | 6.58s (CP 6.35s)   | 8.69s (CP 8.41s)              | **4.85s (CP 4.63s)**          |
| Linux 1-TU inc (`schema_defs.cpp`)     | 6.33s (CP 6.12s)   | 4.86s (CP 4.61s)              | **4.69s (CP 4.47s)**          |
| Linux 1-TU inc (`registry_test.cpp`)   | 2.76s (CP 2.54s)   | 1.82s (CP 1.58s)              | **1.03s (CP 0.82s)**          |

Across the full Ring 2 host (`//:host_binaries`), `host_pch` cut clean rebuilds
from `33.74s` to `23.79s` on Windows (-29.5%, CP `29.77s` -> `18.57s`) and
`10.78s` to `7.84s` on Linux (-27.3%, CP `9.79s` -> `7.20s`), with one-time cold
PCH builds of `7.27s` (Windows) and `2.60s` (Linux). Beyond beating C++23
modules on every compile metric (no `CppModuleDepsScanning` or serialized `.pcm`
chains), binary PCH preserves full `clang-tidy` compatibility:
`scripts/bbuild.py compdb` strips `-include-pch`, whereas Clang `.pcm` files
embed the exact LLVM commit SHA and are rejected by external `clang-tidy`
binaries whose LLVM revision differs from `xclang`.

## Clean Builds at the Pinned Engine

Use `scripts/build-native.ps1` (Windows) and `scripts/build-native.sh` (Linux)
only for a clean build at the pinned engine: both run
`git submodule update --init` (resetting `vendor/engrave`), `scripts/prepare.py`
(refusing a modified engine), and `scripts/check_build_inputs.py --check`, then
build into `build/<profile>` (`build/release` by default):

```powershell
# Windows (-Profile debug selects another profile)
pwsh -NoProfile -File scripts/build-native.ps1 -Jobs 12
```

```bash
# Linux (positional args: [jobs] [build_dir] [engine_source] [profile])
bash scripts/build-native.sh 8
```

### Running the Development Binary

All third-party C/C++ libraries are statically linked, so development builds run
directly without adding Pixi native library directories to `PATH` or
`LD_LIBRARY_PATH`:

```powershell
build/release/engrave-mcp.exe --resources .runtime/assets `
  --soundfont .runtime/soundfonts/FluidR3Mono_GM.sf3
```

## Standalone Test Binaries

`tests/run_lanes.py` builds the targets selected lanes need automatically
(unless `--no-build` is passed). When invoking standalone test scripts directly,
build any needed targets with `scripts/bbuild.py`:

```powershell
pixi run --locked python scripts/bbuild.py --profile release -j 12 build live_export_test staging_test semantic_dump
# On Linux, add publication_test; for the full engine test closure, build engine_tests.
```

- `live_export_test`: direct engine live export oracle
- `staging_test`: staging folder permissions and DACL tests
- `publication_test`: Linux fsync ordering and failure injection tests
- `semantic_dump`: engine dump tool used by golden and semantic checks

## Packaging

Windows:

```powershell
pixi run python scripts/package_windows.py `
  --binary build/release/engrave-mcp.exe --output artifacts/windows-next `
  --soundfont .runtime/soundfonts/FluidR3Mono_GM.sf3
```

Linux:

```bash
pixi run --locked python scripts/package_linux.py \
  --binary build/release/engrave-mcp --output artifacts/linux-next \
  --soundfont .runtime/soundfonts/FluidR3Mono_GM.sf3
```

`package_linux.py` strips the copied ELF executable by default (pass `--no-strip`
to keep symbols); `package_windows.py` leaves the MSVC-ABI executable untouched
because release debug symbols live externally in PDB files (it accepts
`--no-strip` for compatibility). Both packagers leave the staged `build/<profile>` binary untouched, record
`unstripped_executable_sha256` in `manifest.json`, verify that no non-system or
non-glibc shared libraries are linked, collect third-party notices for all
statically linked dependencies, and stage assets directly from `vendor/engrave`. The Windows packager validates that the executable imports only built-in Windows system and Universal CRT DLLs (all third-party C/C++ libraries and the C++ runtime are statically linked, so no Visual C++ Redistributable installation is needed on Windows 10/11).
Pass the optional `--soundfont` argument to copy a SoundFont
into the bundle (custom SoundFonts other than `FluidR3Mono_GM.sf3` also require
`--soundfont-license`). A packaged binary automatically resolves its adjacent
`assets/` directory without needing `--resources`.

### GitHub Releases

Push a tag that matches the host version, such as `v0.1.0` or `v0.1.0-rc.1`,
to run the [release workflow](../../.github/workflows/release.yml).
It builds and smoke-tests a Windows x86_64 ZIP and a Linux x86_64 tarball
(Ubuntu 24.04 glibc baseline), each with `FluidR3Mono_GM.sf3` and the required
license notices. Versions containing `-` are published as prereleases.
Manual dispatch runs the same checks and uploads dry-run archives as workflow
artifacts without publishing a release.

## Smoke Tests and Lanes

Run the smoke and transport tests against a built binary:

```powershell
$env:ENGRAVE_MCP_RESOURCES = "$PWD/.runtime/assets"
pixi run python tests/integration/test_mcp_smoke.py
pixi run python tests/integration/test_transport.py build/release/engrave-mcp.exe
```

For the full acceptance runner, engine gate, and CI coverage, see
[validation.md](validation.md).

## Layout Rules

- Host sources in `engrave_mcp/` include only public engine headers under
  `engrave/...`, enforced by `scripts/check_native_includes.py`.
- `engrave_mcp/tools.json` is generated by `registry_dump` and validated by
  `registry_check`; do not edit it manually.
- `build/`, `bazel-*`, `.pixi/`, `.runtime/`, `artifacts/`, `notes/`,
  `.worktrees/`, `AGENTS.local.md`, and `docs/do_not_commit/` are gitignored.

## Code Formatting and Linting

```powershell
pixi run format -- .
pixi run format-check
pixi run lint
pixi run format -- --engine vendor/engrave
pixi run format-check -- --engine
pixi run lint -- --engine
pixi run setup-hooks
```

- **Backends**: `scripts/format.py --backend {auto,clice,clang-format} -j N`
  uses `clice` when a usable binary, root `clice.toml`, and compilation database
  are present, otherwise `clang-format`.
  `scripts/lint.py --backend {auto,clice,clang-tidy} -j N` keeps `auto` host
  checks scoped through `clang-tidy`; explicit `clice` checks the entire
  database including the engine. Python uses Ruff, Markdown/JSON/YAML use
  Prettier, and TOML uses Taplo regardless of the C++ backend.
- **Compilation databases**: Root `clice.toml` maps profile databases
  (`build/release`, `build/dist`, `build/debug`, `build/releasedbg`, `build/asan`,
  `build/tsan`) and excludes vendored third-party code and `.pixi/` headers from
  lint and format.
  Generate a profile database with `scripts/bbuild.py --profile <profile> compdb`
  (via `bazel aquery` with inline `xclang` flags). Both `scripts/lint.py` and `vendor/engrave/tools/lint.py`
  auto-select the newest `compile_commands.json` across `build/<profile>/` and
  the repo root. Keep one root `clice` project for host and engine.
- **Config scope & cadence**: Host checks follow root `.clang-format` /
  `.clang-tidy`; `--engine` checks follow `vendor/engrave/.clang-format` /
  `vendor/engrave/.clang-tidy`. Lint touched files per step
  (`pixi run lint -- <paths>` or `pixi run lint -- --engine <paths>`,
  regenerating `compdb` if translation units changed); run full-tree engine
  naming lint (`pixi run lint -- --engine`) at milestones.
- **Pre-commit hooks**: Engine lint runs in parallel across compiled translation
  units and fails on naming diagnostics or empty selections. The host pre-commit
  hook reformats staged files on disk and rejects the commit if anything changed
  so you can review and stage the result; the engine hook checks staged engine
  C++ blobs without modifying the working tree.
