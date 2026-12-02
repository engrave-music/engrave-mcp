# Third-party notices

- `FluidR3Mono_License.md` contains the MIT notice for `FluidR3Mono_GM.sf3`.
  `scripts/bootstrap.py` downloads this SoundFont from `engrave-music/assets`
  (`soundfonts-v1`). The notice is byte-identical to the MuseScore `2.1`
  SoundFont notice
  (SHA-256 `09926f9451f751408abd65162c99343f840234d2a708584808fd46427633063f`).
- `codecs/` contains the license texts from FLAC 1.4.3, LAME 3.100, Opus
  1.5.2, and libopusenc 0.2.1 (including its bundled `resample.c` BSD-3-Clause
  notice), pinned in `vendor/engrave/MODULE.bazel`.
- `deps/` contains the notices from statically built Bazel dependencies.
  - `amc/` for amc 2.8.1
  - `asio/` for the host's `@asio` 1.36.0 (`1.36.0.bcr.1`) dependency (BSL-1.0)
  - `cairo/` for Cairo 1.18.6 (`1.18.6.engrave.1`; elected under LGPL-2.1; dual-licensed LGPL-2.1 / MPL-1.1)
  - `dyn/` for `engrave-music/dyn` 0.1.1
  - `fluidsynth/` for FluidSynth 2.3.3 (`2.3.3.engrave.2`, LGPL-2.1-or-later)
  - `gtl/` for gtl 1.3.1 (Apache-2.0, including its upstream `NOTICE` file attributing `btree.hpp` to The Abseil Authors)
  - `harfbuzz/` for HarfBuzz 12.3.0, including `hb-ucd.cc` (ISC, generated from Unicode 17.0.0 character data under `Unicode-3.0`) and its Microsoft Universal Shaping Engine tables
  - `libpng/` for libpng 1.6.59
  - `loia/` for `engrave-music/loia` 0.7.1 (MIT; attribution for its bundled `vitaut/zmij` MIT-licensed floating-point serializer is recorded in `engine-THIRD_PARTY_NOTICES.md`)
  - `pixman/` for pixman 0.46.4 (`0.46.4.engrave.1`, MIT)
  - `pugixml/` for pugixml 1.15 (`1.15.bcr.1`)
  - `stb_vorbis/` for `stb_vorbis` 1.22 (MIT / Unlicense)
  - `unordered_dense/` for unordered_dense 5.3.3
  - `utfcpp/` for utfcpp 4.1.1
  - `zlib/` for zlib 1.3.2
- `engine/kors_logger-LICENSE` contains the MIT notice from the engine's
  internalized `kors_logger` logging code.
- `engine/mnxdom-LICENSE` contains the MIT notice from the engine's bundled
  mnxdom music theory header.
- `freetype/FTL.TXT` contains the elected FreeType Project License (FTL) from
  the pinned FreeType 2.14.3 module.

Portions of this software are copyright © 2026 The FreeType Project (www.freetype.org). All rights reserved.

Binaries are compiled with the hermetic LLVM/xclang toolchain (`Apache-2.0 WITH LLVM-exception`; Clang/libc++ targeting the MSVC ABI on Windows). All third-party C and C++ dependencies are statically linked via Bazel; no Pixi native shared libraries are bundled. The FreeType notice above covers the statically linked FreeType library.
