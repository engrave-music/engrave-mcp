"""Assemble a relocatable Linux package around a trusted native ELF build.

All third-party C/C++ libraries are statically linked; only host-provided
glibc / dynamic loader / VDSO entries may appear in ldd output.
"""

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import stat
import subprocess
import sys
from pathlib import Path

from _package_common import (
    collect_package_notices,
    resolve_engine_root,
    stage_engine_assets,
    stage_package_notices,
    stage_soundfont,
    validate_soundfont,
)
from engrave_testing.paths import pixi_env

ROOT = Path(__file__).resolve().parents[1]
NATIVE_ENV = pixi_env(ROOT)


HOST_RUNTIME = (
    re.compile(
        r"^(?:libc|libm|libmvec|libpthread|libdl|librt|libresolv|libutil|libanl|libBrokenLocale|libthread_db|libc_malloc_debug)\.so(?:\.|$)"
    ),
    re.compile(r"^libnss_.*\.so(?:\.|$)"),
    re.compile(r"^libnsl\.so\.1$"),
    re.compile(r"^ld-linux.*\.so(?:\.|$)"),
    re.compile(r"^linux-vdso\.so(?:\.|$)"),
)
LDD_LINE = re.compile(r"^\s*(?P<name>\S+)(?:\s+=>\s+(?P<path>.*?))?(?:\s+\(0[xX][0-9a-fA-F]+\))?\s*$")
GLIBC_SYMBOL_VERSION = re.compile(r"\bGLIBC_(\d+(?:\.\d+)+)\b")
CLEAN_LDD_ENV = {"PATH": "/usr/bin:/bin", "LANG": "C.UTF-8"}


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def find_strip():
    native_bin = NATIVE_ENV / "bin"
    for name in ("strip", "x86_64-conda-linux-gnu-strip", "llvm-strip"):
        candidate = native_bin / name
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return str(candidate)
    tool = shutil.which("strip") or shutil.which("llvm-strip")
    if tool is None:
        raise RuntimeError("strip or llvm-strip is required; install one or pass --no-strip")
    return tool


def find_elf_version_inspector():
    native_bin = NATIVE_ENV / "bin"
    candidates = (
        ("readelf", ["--version-info"]),
        ("x86_64-conda-linux-gnu-readelf", ["--version-info"]),
        ("llvm-readelf", ["--version-info"]),
        ("objdump", ["-p"]),
        ("x86_64-conda-linux-gnu-objdump", ["-p"]),
        ("llvm-objdump", ["-p"]),
    )
    for name, flags in candidates:
        candidate = native_bin / name
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return [str(candidate), *flags]
    for name, flags in (
        ("readelf", ["--version-info"]),
        ("llvm-readelf", ["--version-info"]),
        ("objdump", ["-p"]),
        ("llvm-objdump", ["-p"]),
    ):
        tool = shutil.which(name)
        if tool is not None:
            return [tool, *flags]
    raise RuntimeError("readelf, llvm-readelf, or objdump is required to inspect ELF GLIBC symbol versions")


def parse_glibc_symbol_versions(text, source):
    versions = sorted(
        set(GLIBC_SYMBOL_VERSION.findall(text)),
        key=lambda item: tuple(int(part) for part in item.split(".")),
    )
    if not versions:
        raise RuntimeError(f"No GLIBC_* symbol version requirements found in {source}")
    return {
        "max_required_glibc": versions[-1],
        "required_glibc_symbols": [f"GLIBC_{version}" for version in versions],
    }


def elf_glibc_symbol_versions(target):
    command = [*find_elf_version_inspector(), str(target)]
    result = subprocess.run(
        command,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=CLEAN_LDD_ENV,
    )
    if result.returncode:
        detail = (result.stderr or result.stdout).strip()
        raise RuntimeError(f"{command[0]} failed for {target} (exit {result.returncode}): {detail}")
    return parse_glibc_symbol_versions(result.stdout, target)


def is_host_runtime(soname):
    return any(pattern.match(soname) for pattern in HOST_RUNTIME)


def parse_ldd(text, source):
    if "not a dynamic executable" in text or "statically linked" in text:
        raise RuntimeError(f"{source} is not a dynamically linked ELF; expected host glibc dynamic linkage")
    entries = []
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        if "not found" in line:
            name = line.split("=>", 1)[0].strip() or line
            raise RuntimeError(f"Unresolved dependency from {source}: {name}")
        match = LDD_LINE.fullmatch(line)
        if not match:
            raise RuntimeError(f"Unexpected ldd output for {source}: {line!r}")
        soname = Path(match.group("name")).name
        path = (match.group("path") or "").strip() or None
        if soname in {"", ".", ".."}:
            raise RuntimeError(f"Unsafe dependency name in ldd output for {source}: {soname!r}")
        entries.append((soname, path))
    if not entries:
        raise RuntimeError(f"ldd reported no dependencies for {source}")
    return entries


def ldd_entries(ldd, target, environment=None):
    result = subprocess.run(
        [ldd, "-r", str(target)],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=environment,
    )
    if result.returncode or "not found" in result.stderr or "undefined symbol" in result.stderr:
        detail = (result.stderr or result.stdout).strip()
        raise RuntimeError(f"ldd failed for {target} (exit {result.returncode}): {detail}")
    return parse_ldd(result.stdout, target)


def validate_host_only_dependencies(entries, source):
    for soname, path in entries:
        if not is_host_runtime(soname):
            raise RuntimeError(f"Unexpected non-glibc dependency from {source}: {soname} ({path})")


def copy_checked(source, destination):
    source = source.resolve(strict=True)
    if not source.is_file():
        raise RuntimeError(f"Not a regular file: {source}")
    if os.path.lexists(destination):
        raise RuntimeError(f"Refusing to overwrite package file: {destination}")
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, destination)


def validate_package(output, ldd):
    root = output.resolve()
    executable = root / "engrave-mcp"
    entries = ldd_entries(ldd, executable, CLEAN_LDD_ENV)
    validate_host_only_dependencies(entries, executable)


def glibc_metadata(ldd, entries, symbol_versions):
    name, version = os.confstr("CS_GNU_LIBC_VERSION").split()
    result = subprocess.run(
        [ldd, "--version"],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=CLEAN_LDD_ENV,
    )
    version_output = result.stdout or result.stderr
    lines = version_output.splitlines()
    ldd_version = lines[0].strip() if lines else ""
    if not name:
        name = "glibc" if ("glibc" in ldd_version.lower() or "gnu libc" in ldd_version.lower()) else ""
    if not version:
        match = re.search(r"(\d+\.\d+(?:\.\d+)?)", ldd_version)
        if match:
            version = match.group(1)
    if name.lower() != "glibc" or not version:
        raise RuntimeError(f"Could not determine the host glibc baseline (libc={name!r}, version={version!r})")
    return {
        "name": name,
        "version": version,
        "ldd_version": ldd_version,
        "libc_path": next((path for soname, path in entries if soname == "libc.so.6"), None),
        "max_required_glibc": symbol_versions["max_required_glibc"],
        "required_glibc_symbols": symbol_versions["required_glibc_symbols"],
        "architecture": platform.machine(),
        "platform": sys.platform,
        "scope": "version is the host glibc at package time; max_required_glibc and required_glibc_symbols are extracted from the ELF dynamic symbol version table.",
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=ROOT / "artifacts/linux-package")
    parser.add_argument("--binary", type=Path, help="Override the built executable")
    parser.add_argument("--no-strip", action="store_true", help="Keep symbols in the packaged executable")
    parser.add_argument(
        "--source-root",
        type=Path,
        help="Override engine root (default: vendor/engrave)",
    )
    parser.add_argument(
        "--check-notices",
        action="store_true",
        help="Validate all required package notices without packaging",
    )
    parser.add_argument("--soundfont", type=Path, help="Bundle this SoundFont file")
    parser.add_argument(
        "--soundfont-license",
        type=Path,
        help="License notice for a custom SoundFont (optional for FluidR3Mono_GM.sf3)",
    )
    args = parser.parse_args()

    engine_root = resolve_engine_root(ROOT, args.source_root)
    notices = collect_package_notices(ROOT, engine_root)

    if args.check_notices:
        print(f"Validated {len(notices)} package notices across superproject, engine, codecs, and fonts:")
        for cat, src, dst in notices:
            print(f"  [{cat}] {src} -> licenses/{dst}")
        return

    if sys.platform != "linux":
        raise SystemExit("Linux packaging must run on Linux")

    notices.extend(validate_soundfont(args.soundfont, args.soundfont_license))
    output = args.output.resolve()
    binary = (args.binary or ROOT / "build/release/engrave-mcp").resolve()

    if os.path.lexists(output):
        if not output.is_dir() or any(output.iterdir()):
            raise SystemExit("Package output must be empty; choose a new --output directory")
    if not binary.is_file():
        raise RuntimeError(f"Missing native Linux executable: {binary}")
    with binary.open("rb") as stream:
        if stream.read(4) != b"\x7fELF":
            raise RuntimeError(f"Not an ELF executable: {binary}")

    ldd = "/usr/bin/ldd"
    patchelf = str(NATIVE_ENV / "bin/patchelf")
    if not Path(ldd).is_file():
        raise RuntimeError("ldd is required")
    if not Path(patchelf).is_file():
        raise RuntimeError("patchelf is required")
    strip = None if args.no_strip else find_strip()

    interpreter = subprocess.check_output([patchelf, "--print-interpreter", str(binary)], text=True).strip()
    if interpreter != "/lib64/ld-linux-x86-64.so.2":
        raise RuntimeError(f"Unexpected executable interpreter: {interpreter}")
    entries = ldd_entries(ldd, binary, CLEAN_LDD_ENV)
    validate_host_only_dependencies(entries, binary)

    output.mkdir(parents=True, exist_ok=True)
    if any(output.iterdir()):
        raise SystemExit("Package output must be empty; choose a new --output directory")

    executable = output / "engrave-mcp"
    copy_checked(binary, executable)
    unstripped_executable_sha256 = digest(executable)
    if strip is not None:
        executable.chmod(executable.stat().st_mode | stat.S_IWUSR)
        subprocess.run([strip, "--strip-all", str(executable)], check=True)
    symbol_versions = elf_glibc_symbol_versions(executable)
    glibc = glibc_metadata(ldd, entries, symbol_versions)

    stage_engine_assets(engine_root, output / "assets")
    stage_soundfont(args.soundfont, output / "soundfonts")
    stage_package_notices(output / "licenses", notices)

    validate_package(output, ldd)
    files = {
        path.relative_to(output).as_posix(): {
            "bytes": path.stat().st_size,
            "sha256": digest(path),
        }
        for path in sorted(output.rglob("*"))
        if path.is_file()
    }
    total_bytes = sum(item["bytes"] for item in files.values())
    manifest = {
        "files": files,
        "total_bytes": total_bytes,
        "unstripped_executable_sha256": unstripped_executable_sha256,
        "glibc_baseline": glibc,
        "interpreter": interpreter,
        "build_path_strings": (["engrave-mcp"] if str(ROOT).encode() in executable.read_bytes() else []),
        "validation": {
            "scope": "local packaging host only",
            "runtime_smoke_test": "not run by this packaging script",
            "ldd": {
                "environment": CLEAN_LDD_ENV,
                "non_glibc_dependencies": {},
            },
        },
        "limitations": [
            "glibc, the dynamic loader, and the kernel VDSO are host-provided and not bundled.",
            "Compatibility with other distributions, glibc versions, or architectures is not claimed.",
            "Linux assets are found beside /proc/self/exe, with argv[0] as a fallback when procfs is unavailable.",
            "This script does not run the packaged server or verify MCP, rendering, or audio behavior.",
        ],
        "note": "Relocatable Linux package with third-party licenses.",
    }
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(json.dumps({"output": str(output), "files": len(files), "bytes": total_bytes}))


if __name__ == "__main__":
    main()
