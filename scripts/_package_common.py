"""Notices and assets shared by the native package builders."""

import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

from bootstrap import SOUNDFONT_SHA256

Notice = tuple[str, Path, str]

REQUIRED_HOST_NOTICES = (
    "FluidR3Mono_License.md",
    "README.md",
    "codecs/flac/COPYING.FDL",
    "codecs/flac/COPYING.GPL",
    "codecs/flac/COPYING.LGPL",
    "codecs/flac/COPYING.Xiph",
    "codecs/lame/COPYING",
    "codecs/lame/LICENSE",
    "codecs/opus/COPYING",
    "codecs/opusenc/COPYING",
    "codecs/opusenc/RESAMPLE-COPYING",
    "deps/amc/LICENSE",
    "deps/asio/COPYING",
    "deps/asio/LICENSE_1_0.txt",
    "deps/base/LICENSE",
    "deps/cairo/COPYING",
    "deps/cairo/COPYING-LGPL-2.1",
    "deps/cairo/COPYING-MPL-1.1",
    "deps/dyn/LICENSE",
    "deps/fluidsynth/LICENSE",
    "deps/glaze/LICENSE",
    "deps/gtl/LICENSE",
    "deps/gtl/NOTICE",
    "deps/harfbuzz/COPYING",
    "deps/harfbuzz/hb-ucd-COPYING",
    "deps/harfbuzz/ms-use-COPYING",
    "deps/libpng/LICENSE",
    "deps/pixman/COPYING",
    "deps/pugixml/LICENSE.md",
    "deps/stb_vorbis/LICENSE",
    "deps/unordered_dense/LICENSE",
    "deps/utfcpp/LICENSE",
    "deps/zlib/LICENSE",
    "engine/kors_logger-LICENSE",
    "engine/mnxdom-LICENSE",
    "freetype/FTL.TXT",
)

ENGINE_THIRDPARTY_NOTICES = (("src/importexport/midi/thirdparty/beatroot/COPYING", "thirdparty-beatroot-COPYING"),)


def staged_font_dirs(engine_root: Path) -> tuple[str, ...]:
    manifest = json.loads((engine_root / "engrave/assets.json").read_text(encoding="utf-8"))
    dirs = set()
    for target in manifest.get("files", {}):
        parts = Path(target).parts
        if len(parts) >= 3 and parts[0] == "fonts" and parts[1] != "smufl":
            dirs.add(parts[1])
    if not dirs:
        raise RuntimeError(f"No staged font directories found in {engine_root / 'engrave/assets.json'}")
    return tuple(sorted(dirs))


def resolve_engine_root(root: Path, override: Path | None = None) -> Path:
    return (override or root / "vendor/engrave").resolve()


def _require_notice(path: Path) -> None:
    if not path.is_file():
        raise RuntimeError(f"Missing required package notice: {path}")


def _validate_destinations(notices: list[Notice]) -> None:
    seen = set()
    for _, _, destination in notices:
        key = destination.casefold()
        if "gplv2.txt" in key.split("/") or "fdk-aac" in key or "vc14_runtime" in key or "vcredist" in key:
            raise RuntimeError(f"Forbidden package notice: {destination}")
        if key in seen:
            raise RuntimeError(f"Duplicate package notice destination: {destination}")
        seen.add(key)


def collect_package_notices(root: Path, engine_root: Path) -> list[Notice]:
    """Return (category, source, path relative to the package's license directory)."""
    host_notices = root / "licenses"
    _require_notice(root / "LICENSE")
    for relative in REQUIRED_HOST_NOTICES:
        _require_notice(host_notices / relative)

    notices = [("host", root / "LICENSE", "LICENSE")]
    notices.extend(
        ("host", path, path.relative_to(host_notices).as_posix())
        for path in sorted(host_notices.rglob("*"))
        if path.is_file()
    )

    engine_license = engine_root / "LICENSE.txt"
    _require_notice(engine_license)
    engine_licenses = [path for path in sorted(engine_root.glob("LICENSE*")) if path.is_file()]
    notices.extend(("engine", path, f"engine-{path.name}") for path in engine_licenses)
    for source, destination in (
        ("THIRD_PARTY_NOTICES.md", "engine-THIRD_PARTY_NOTICES.md"),
        *ENGINE_THIRDPARTY_NOTICES,
    ):
        path = engine_root / source
        _require_notice(path)
        notices.append(("engine", path, destination))

    fonts_root = engine_root / "fonts"
    for source, destination in (
        ("README.md", "font-README.md"),
        ("OFL.txt", "font-OFL.txt"),
        ("smufl/README.md", "font-smufl-README.md"),
    ):
        path = fonts_root / source
        _require_notice(path)
        notices.append(("font", path, destination))
    for font in staged_font_dirs(engine_root):
        directory = fonts_root / font
        found = [
            path
            for path in sorted(directory.glob("*"))
            if path.is_file() and any(word in path.name.upper() for word in ("OFL", "LICENSE", "COPYING", "README"))
        ]
        # The shared fonts README supplies the MScore notice.
        if not found and font != "mscore":
            raise RuntimeError(f"Missing notice for staged font: {directory}")
        notices.extend(("font", path, f"font-{font}-{path.name}") for path in found)

    _validate_destinations(notices)
    return notices


def _file_sha256(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def validate_soundfont(soundfont: Path | None, soundfont_license: Path | None = None) -> list[Notice]:
    if soundfont is None:
        if soundfont_license is not None:
            raise RuntimeError("--soundfont-license requires --soundfont")
        return []
    if not soundfont.is_file():
        raise RuntimeError(f"SoundFont is not a regular file: {soundfont}")
    if soundfont_license is not None:
        if not soundfont_license.is_file():
            raise RuntimeError(f"SoundFont license is not a regular file: {soundfont_license}")
        return [("soundfont", soundfont_license, f"soundfont-{soundfont_license.name}")]
    if _file_sha256(soundfont) == SOUNDFONT_SHA256:
        return []
    raise RuntimeError(f"Custom SoundFont {soundfont.name} requires --soundfont-license")


def stage_package_notices(destination: Path, notices: list[Notice]) -> None:
    _validate_destinations(notices)
    for _, source, relative in notices:
        target = destination / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)


def stage_engine_assets(engine_root: Path, destination: Path) -> None:
    subprocess.run([sys.executable, str(engine_root / "tools/install_assets.py"), str(destination)], check=True)
    if not (destination / "assets.json").is_file():
        raise RuntimeError(f"Missing staged asset manifest: {destination / 'assets.json'}")


def stage_soundfont(soundfont: Path | None, destination: Path) -> None:
    if soundfont is None:
        return
    if not soundfont.is_file():
        raise RuntimeError(f"SoundFont is not a regular file: {soundfont}")
    destination.mkdir(parents=True, exist_ok=True)
    shutil.copy2(soundfont, destination / soundfont.name)
