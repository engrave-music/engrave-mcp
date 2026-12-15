#!/usr/bin/env python3
"""Run Bazel (xclang) builds with shared caches and stage binaries into build/<profile>."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import urllib.parse
import urllib.request
from collections.abc import Sequence
from pathlib import Path

_SCRIPTS_DIR = str(Path(__file__).resolve().parent)
if _SCRIPTS_DIR not in sys.path:
    sys.path.insert(0, _SCRIPTS_DIR)

from _bazel_common import find_bazel as _find_bazel  # noqa: E402
from _bazel_common import sanitize_bazel_env  # noqa: E402

PROFILES = ("release", "dist", "debug", "releasedbg", "asan", "tsan")
MIB = 1024 * 1024
MODULE_INTERFACE_EXTENSIONS = frozenset({".cppm", ".ixx", ".ccm"})
_COMPDB_SOURCE_EXTENSIONS = (".cppm", ".ixx", ".ccm", ".cpp", ".cc", ".cxx", ".c")
_COMPDB_SKIP_EXTENSIONS = (".h", ".hpp", ".s", ".pcm")
_COMPDB_VALUE_FLAGS = frozenset(
    {
        "-o",
        "-c",
        "-x",
        "-Xclang",
        "-I",
        "-iquote",
        "-isystem",
        "-stdlib++-isystem",
        "-idirafter",
        "-imsvc",
        "-include",
        "-include-pch",
        "-MF",
        "-MT",
        "-MQ",
        "-D",
        "-U",
        "-L",
        "-fmodule-output",
        "-fmodule-file",
        "-fprebuilt-module-path",
    }
)

HOST_BINARIES = {
    "engrave-mcp",
    "engrave-mcp-test",
    "host_api_test",
    "staging_test",
    "publication_test",
    "registry_dump",
    "registry_test",
}
HOST_TARGETS: dict[str, list[str]] = {
    **{name: [f"//:{name}"] for name in HOST_BINARIES},
    "engrave_mcp": ["//:engrave-mcp"],
    "engrave_mcp_test": ["//:engrave-mcp-test"],
    "registry_check": ["//:registry_dump", "//:registry_test"],
    "host_binaries": ["//:host_binaries"],
    "all_binaries": ["//:all_binaries"],
}


def expected_host_outputs(labels: Sequence[str]) -> list[str]:
    names = {label.split(":", 1)[1] for label in labels if label.startswith(("//:", ":"))}
    expected = HOST_BINARIES.intersection(names)
    if names.intersection({"host_binaries", "all_binaries"}):
        expected.update(HOST_BINARIES)
        if not sys.platform.startswith("linux"):
            expected.discard("publication_test")
    suffix = ".exe" if os.name == "nt" else ""
    return sorted(name + suffix for name in expected)


def resolve_targets(names: list[str]) -> list[str]:
    labels: list[str] = []
    for name in names:
        if name.startswith(("//", "@", ":")):
            expanded = [name]
        elif name in HOST_TARGETS:
            expanded = HOST_TARGETS[name]
        else:
            expanded = [f"@engrave//:{name}"]
        for label in expanded:
            if label not in labels:
                labels.append(label)
    return labels


def engine_git_revision(engine_dir: Path) -> str:
    try:
        sha = subprocess.check_output(
            ["git", "-C", str(engine_dir), "rev-parse", "HEAD"],
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
        return sha[:7] if len(sha) >= 7 else ""
    except (OSError, subprocess.CalledProcessError):
        return ""


def find_bazel(pixi_prefix: Path) -> str:
    try:
        return _find_bazel(pixi_prefix)
    except FileNotFoundError as exc:
        raise SystemExit(str(exc)) from exc


def _uri_to_path(uri: str) -> Path | None:
    parsed = urllib.parse.urlparse(uri)
    if parsed.scheme != "file":
        return None
    raw = urllib.request.url2pathname(parsed.path)
    return Path(raw)


def stage_bep_outputs(
    bep_path: Path, out_dir: Path, *, expected_binaries: Sequence[str] = (), stage_sibling_pdbs: bool = False
) -> int:
    named_sets: dict[str, dict] = {}
    root_ids: dict[str, list[str]] = {
        "default": [],
        "runtime_dynamic_libraries": [],
        "pdb_file": [],
    }
    for line in bep_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line.strip():
            continue
        event = json.loads(line)
        if "namedSetOfFiles" in event:
            set_id = event.get("id", {}).get("namedSet", {}).get("id")
            if set_id:
                named_sets[set_id] = event["namedSetOfFiles"]
        elif "completed" in event:
            for group in event["completed"].get("outputGroup", []):
                if (name := group.get("name")) in root_ids:
                    if group.get("incomplete"):
                        raise RuntimeError(f"BEP output group {name} is incomplete")
                    for fs in group.get("fileSets", []):
                        if "id" in fs:
                            root_ids[name].append(fs["id"])

    visited: set[str] = set()
    # Default outputs take precedence over runtime files with the same basename.
    stack = root_ids["runtime_dynamic_libraries"] + root_ids["pdb_file"] + root_ids["default"]
    files: list[Path] = []
    while stack:
        sid = stack.pop()
        if sid in visited:
            continue
        if sid not in named_sets:
            raise RuntimeError(f"BEP references undefined file set {sid}")
        visited.add(sid)
        node = named_sets[sid]
        for f in node.get("files", []):
            uri = f.get("uri")
            p = _uri_to_path(uri) if uri else None
            if p is None:
                raise RuntimeError(f"BEP output has no local file URI: {f}")
            files.append(p)
        for child in node.get("fileSets", []):
            if "id" in child:
                stack.append(child["id"])

    outputs: dict[str, Path] = {}
    for src in files:
        if not src.is_file():
            raise RuntimeError(f"BEP output missing on disk: {src}")
        if os.name == "nt" and src.suffix.lower() not in {".exe", ".dll", ".pdb"}:
            continue
        if os.name != "nt":
            shared_library = src.suffix == ".so" or ".so." in src.name
            if not shared_library and (src.suffix in {".a", ".o", ".h", ".pch", ".pcm"} or not os.access(src, os.X_OK)):
                continue
        outputs.setdefault(os.path.normcase(src.name), src)
        if os.name == "nt" and stage_sibling_pdbs and src.suffix.lower() == ".exe":
            sibling = src.with_suffix(".pdb")
            if sibling.is_file():
                outputs.setdefault(os.path.normcase(sibling.name), sibling)
    if not outputs:
        raise RuntimeError(f"No binaries or runtime libraries staged from {bep_path}")
    missing = sorted(set(expected_binaries) - outputs.keys())
    if missing:
        raise RuntimeError(f"BEP omitted requested binaries: {', '.join(missing)}")

    out_dir.mkdir(parents=True, exist_ok=True)
    for src in outputs.values():
        dst = out_dir / src.name
        if dst.is_file() and dst.stat().st_size == src.stat().st_size:
            with dst.open("rb") as existing, src.open("rb") as incoming:
                if hashlib.file_digest(existing, "sha256").digest() == hashlib.file_digest(incoming, "sha256").digest():
                    continue
        with tempfile.NamedTemporaryFile(dir=out_dir, delete=False) as tmp:
            staged = Path(tmp.name)
        try:
            shutil.copy2(src, staged)
            staged.chmod(0o755)
            if os.name == "nt" and dst.exists() and not os.access(dst, os.W_OK):
                dst.chmod(0o755)
            os.replace(staged, dst)
        finally:
            staged.unlink(missing_ok=True)
    return 0


def _resolve_bazel_path(rel: str, execroot: Path, output_base: Path) -> Path:
    if rel.startswith("external/"):
        ext_cand = output_base / rel
        if ext_cand.exists():
            return ext_cand.resolve()
    cand = execroot / rel
    if cand.exists():
        return cand.resolve()
    return cand


def _expand_clang_cfg(
    cfg_path: Path,
    execroot: Path,
    output_base: Path,
    seen: set[Path] | None = None,
) -> list[str]:
    if seen is None:
        seen = set()
    resolved_cfg = cfg_path.resolve()
    if resolved_cfg in seen:
        return []
    seen.add(resolved_cfg)

    out: list[str] = []
    for raw_line in cfg_path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        tokens = shlex.split(line, posix=True)
        i = 0
        while i < len(tokens):
            tok = tokens[i]
            if tok in {"-static-libstdc++", "-static-libgcc"}:
                i += 1
                continue
            if tok.startswith("@") and len(tok) > 1:
                nested = (cfg_path.parent / tok[1:]).resolve()
                if nested.is_file():
                    out.extend(_expand_clang_cfg(nested, execroot, output_base, seen))
                else:
                    out.append(tok)
                i += 1
                continue
            if tok == "-L" and i + 1 < len(tokens):
                i += 2
                continue
            if tok.startswith(("-L", "-rtlib=", "-fuse-ld=", "-unwindlib=", "--unwindlib=", "-Wl,", "--ld-path=")):
                i += 1
                continue
            if tok in {
                "-stdlib++-isystem",
                "-isystem",
                "-idirafter",
                "-I",
                "-imsvc",
                "-Xmicrosoft-windows-sys-root",
            } and i + 1 < len(tokens):
                rel = tokens[i + 1]
                out.extend([tok, str(_resolve_bazel_path(rel, execroot, output_base)).replace("\\", "/")])
                i += 2
                continue
            for prefix in ("--sysroot=", "-resource-dir=", "-imsvc", "/winsysroot:", "-winsysroot:"):
                if tok.startswith(prefix) and len(tok) > len(prefix):
                    rel = tok[len(prefix) :]
                    tok = prefix + str(_resolve_bazel_path(rel, execroot, output_base)).replace("\\", "/")
                    break
            out.append(tok)
            i += 1
    if "-stdlib++-isystem" in out:
        out = [tok for tok in out if not tok.startswith("-stdlib=")]
    return out


def generate_compdb(
    bazel: str,
    root: Path,
    env: dict[str, str],
    compdb_flags: list[str],
    common_flags: list[str],
    labels: list[str],
    out_dir: Path,
    startup_flags: Sequence[str] = (),
) -> int:
    rc = subprocess.call([bazel, *startup_flags, "build", "--nobuild", *compdb_flags, *labels], cwd=root, env=env)
    if rc != 0:
        return rc

    info_res = subprocess.run(
        [bazel, *startup_flags, "info", *common_flags, "execution_root"],
        cwd=root,
        env=env,
        capture_output=True,
        text=True,
    )
    if info_res.returncode != 0:
        sys.stderr.write(info_res.stderr)
        return info_res.returncode
    execroot = Path(info_res.stdout.strip())
    output_base = execroot.parent.parent if execroot.parent.name == "execroot" else execroot
    root_resolved = root.resolve()
    root_posix = str(root_resolved).replace("\\", "/")

    query = f'mnemonic("CppCompile|CppModulePrecompile", deps({" + ".join(labels)}))'
    aq = subprocess.run(
        [bazel, *startup_flags, "aquery", "--output=jsonproto", "--include_artifacts=false", *compdb_flags, query],
        cwd=root,
        env=env,
        capture_output=True,
        text=True,
    )
    if aq.returncode != 0:
        sys.stderr.write(aq.stderr)
        return aq.returncode

    cfg_cache: dict[str, list[str]] = {}
    seen_units: set[tuple[Path, tuple[str, ...]]] = set()
    data = json.loads(aq.stdout)
    entries: list[dict[str, object]] = []
    for action in data.get("actions", []):
        if action.get("mnemonic") == "CppModuleCodegen":
            continue
        raw_args = list(action.get("arguments", []))
        if not raw_args:
            continue
        src_arg: str | None = None
        src_idx: int | None = None
        out_arg: str | None = None
        has_precompile = False
        idx = 1
        while idx < len(raw_args):
            tok = raw_args[idx]
            if tok == "-c" and idx + 1 < len(raw_args):
                src_arg = raw_args[idx + 1]
                src_idx = idx + 1
                idx += 2
                continue
            if tok == "-o" and idx + 1 < len(raw_args):
                out_arg = raw_args[idx + 1]
                idx += 2
                continue
            if tok == "--precompile":
                has_precompile = True
                idx += 1
                continue
            if tok in _COMPDB_VALUE_FLAGS and idx + 1 < len(raw_args):
                idx += 2
                continue
            if not tok.startswith(("-", "@")) and src_arg is None and tok.lower().endswith(_COMPDB_SOURCE_EXTENSIONS):
                src_arg = tok
                src_idx = idx
            idx += 1

        if not src_arg or src_arg.lower().endswith(_COMPDB_SKIP_EXTENSIONS):
            continue
        if out_arg and "-exec" in out_arg:
            continue
        real_src = _resolve_bazel_path(src_arg, execroot, output_base)
        if not real_src.is_file():
            continue
        is_module_interface = real_src.suffix.lower() in MODULE_INTERFACE_EXTENSIONS
        if not is_module_interface and not real_src.is_relative_to(root_resolved):
            continue

        is_c_source = real_src.suffix.lower() == ".c"
        cooked: list[str] = []
        compiler_path = _resolve_bazel_path(raw_args[0], execroot, output_base)
        cooked.append(str(compiler_path if compiler_path.exists() else raw_args[0]).replace("\\", "/"))

        i = 1
        emitted_compile_src = False
        while i < len(raw_args):
            tok = raw_args[i]
            if tok.startswith("-frandom-seed="):
                i += 1
                continue
            if tok in {
                "-fmodules-reduced-bmi",
                "-fno-modules-reduced-bmi",
                "-fmodule-file-deps",
                "-MD",
                "-static-libstdc++",
                "-static-libgcc",
            }:
                i += 1
                continue
            if tok == "-MF" and i + 1 < len(raw_args):
                i += 2
                continue
            if tok.startswith(("-fmodule-output=", "-fmodule-file=", "-fprebuilt-module-path=")):
                i += 1
                continue
            if tok in {"-fmodule-output", "-fmodule-file", "-fprebuilt-module-path"} and i + 1 < len(raw_args):
                i += 2
                continue
            if tok.startswith("@") and tok.lower().endswith((".modmap.rsp", ".modmap")):
                i += 1
                continue
            if tok == "--precompile":
                i += 1
                continue
            if has_precompile and tok == "-o" and i + 1 < len(raw_args) and raw_args[i + 1].lower().endswith(".pcm"):
                i += 2
                continue
            if tok == "-include-pch" and i + 1 < len(raw_args):
                i += 2
                continue
            if tok == "-include" and i + 1 < len(raw_args):
                inc = raw_args[i + 1]
                resolved_inc = _resolve_bazel_path(inc, execroot, output_base)
                cooked.extend(["-include", str(resolved_inc).replace("\\", "/") if resolved_inc.exists() else inc])
                i += 2
                continue
            if tok.startswith("-include") and len(tok) > len("-include"):
                inc = tok[len("-include") :]
                resolved_inc = _resolve_bazel_path(inc, execroot, output_base)
                cooked.append("-include" + str(resolved_inc).replace("\\", "/") if resolved_inc.exists() else tok)
                i += 1
                continue
            if raw_args[i : i + 4] == ["-Xclang", "-isysroot", "-Xclang", "."]:
                i += 4
                continue
            if (
                tok == "-Xclang"
                and i + 1 < len(raw_args)
                and raw_args[i + 1] in {"-fno-validate-pch", "-fmodules-embed-all-files", "-fmodule-file-home-is-cwd"}
            ):
                i += 2
                continue
            if tok.startswith("--config="):
                rel_cfg = tok[len("--config=") :]
                if rel_cfg not in cfg_cache:
                    cfg_file = _resolve_bazel_path(rel_cfg, execroot, output_base)
                    cfg_cache[rel_cfg] = (
                        _expand_clang_cfg(cfg_file, execroot, output_base) if cfg_file.is_file() else [tok]
                    )
                expanded = cfg_cache[rel_cfg]
                if is_c_source:
                    j = 0
                    while j < len(expanded):
                        if expanded[j] == "-stdlib++-isystem" and j + 1 < len(expanded):
                            j += 2
                            continue
                        cooked.append(expanded[j])
                        j += 1
                else:
                    cooked.extend(expanded)
                i += 1
                continue
            if tok == "-stdlib++-isystem" and is_c_source and i + 1 < len(raw_args):
                i += 2
                continue
            if tok in {"-I", "-iquote", "-isystem", "-stdlib++-isystem", "-idirafter"} and i + 1 < len(raw_args):
                inc = raw_args[i + 1]
                resolved_inc = _resolve_bazel_path(inc, execroot, output_base)
                if (
                    resolved_inc.exists()
                    and resolved_inc.is_relative_to(root_resolved)
                    and "thirdparty" not in resolved_inc.parts
                ):
                    out_flag = "-I" if tok == "-isystem" else tok
                    cooked.extend([out_flag, str(resolved_inc).replace("\\", "/")])
                else:
                    cooked.extend([tok, str(resolved_inc).replace("\\", "/")])
                i += 2
                continue
            if tok.startswith("-I") and len(tok) > 2:
                inc = tok[2:]
                resolved_inc = _resolve_bazel_path(inc, execroot, output_base)
                cooked.append("-I" + str(resolved_inc).replace("\\", "/"))
                i += 1
                continue
            if tok == "-c" and i + 1 < len(raw_args):
                cooked.extend(["-c", str(real_src).replace("\\", "/")])
                emitted_compile_src = True
                i += 2
                continue
            if has_precompile and i == src_idx:
                cooked.extend(["-c", str(real_src).replace("\\", "/")])
                emitted_compile_src = True
                i += 1
                continue
            cooked.append(tok)
            i += 1

        if not emitted_compile_src:
            cooked.extend(["-c", str(real_src).replace("\\", "/")])

        norm_args: list[str] = []
        skip_next = False
        for tok in cooked:
            if skip_next:
                skip_next = False
                continue
            if tok in {"-o", "-MF"}:
                skip_next = True
                continue
            if tok in {"-fPIC", "-fPIE"}:
                continue
            norm_args.append(tok)
        unit_key = (real_src, tuple(norm_args))
        if unit_key in seen_units:
            continue
        seen_units.add(unit_key)

        entry: dict[str, object] = {
            "directory": root_posix,
            "file": str(real_src).replace("\\", "/"),
            "arguments": cooked,
        }
        if out_arg and not (has_precompile and out_arg.lower().endswith(".pcm")):
            entry["output"] = str(execroot / out_arg).replace("\\", "/")
        entries.append(entry)

    out_dir.mkdir(parents=True, exist_ok=True)
    compdb_path = out_dir / "compile_commands.json"
    compdb_path.write_text(json.dumps(entries, indent=2), encoding="utf-8")
    print(f"Wrote {len(entries)} entries to {compdb_path}")
    return 0


def _clean_tmp_dir(tmp_dir: Path) -> int:
    if not tmp_dir.is_dir() or tmp_dir.is_symlink():
        return 0
    removed = 0
    for entry in os.scandir(tmp_dir):
        path = Path(entry.path)
        try:
            if entry.is_dir(follow_symlinks=False):
                shutil.rmtree(path)
            else:
                path.unlink()
            removed += 1
        except FileNotFoundError:
            pass
    return removed


def _collect_cache_files(subdir: Path) -> list[tuple[int, int, Path]]:
    entries: list[tuple[int, int, Path]] = []
    if not subdir.is_dir() or subdir.is_symlink():
        return entries
    stack = [subdir]
    while stack:
        current = stack.pop()
        try:
            with os.scandir(current) as it:
                for entry in it:
                    if entry.is_dir(follow_symlinks=False):
                        stack.append(Path(entry.path))
                    elif entry.is_file(follow_symlinks=False):
                        try:
                            st = entry.stat(follow_symlinks=False)
                        except FileNotFoundError:
                            continue
                        entries.append((st.st_mtime_ns, st.st_size, Path(entry.path)))
        except FileNotFoundError:
            continue
    return entries


def prune_disk_cache(disk_cache: Path, max_bytes: int) -> tuple[int, int, int]:
    """Remove stale tmp/ files and evict oldest ac/ and cas/ entries until <= max_bytes."""
    if max_bytes <= 0:
        raise ValueError("max_bytes must be positive")
    if disk_cache.is_symlink():
        raise ValueError(f"refusing to prune symlinked disk cache: {disk_cache}")
    if not disk_cache.is_dir():
        return (0, 0, 0)

    removed = _clean_tmp_dir(disk_cache / "tmp")
    files = _collect_cache_files(disk_cache / "ac") + _collect_cache_files(disk_cache / "cas")
    before_bytes = sum(size for _, size, _ in files)
    after_bytes = before_bytes

    if after_bytes > max_bytes:
        # Bazel updates entry mtime on disk-cache hits and writes, so oldest-first
        # evicts stale artifacts from earlier commits while retaining the active build.
        files.sort(key=lambda item: (item[0], str(item[2])))
        for _, size, path in files:
            if after_bytes <= max_bytes:
                break
            try:
                path.unlink()
            except FileNotFoundError:
                after_bytes -= size
                continue
            after_bytes -= size
            removed += 1

    return (before_bytes, after_bytes, removed)


def resolve_cache_dir(root: Path, env_var: str, default_rel: str) -> Path:
    override = os.environ.get(env_var, "").strip()
    if override:
        return Path(override).expanduser().resolve()
    return root / default_rel


def _bazelrc_output_user_root(bazelrc: Path) -> Path | None:
    try:
        lines = bazelrc.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return None
    result: Path | None = None
    for raw in lines:
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        try:
            parts = shlex.split(line, comments=True, posix=(os.name != "nt"))
        except ValueError:
            continue
        if not parts or parts[0] != "startup":
            continue
        for idx, tok in enumerate(parts[1:], start=1):
            unquoted = tok.strip('"').strip("'")
            if unquoted.startswith("--output_user_root="):
                val = unquoted[len("--output_user_root=") :].strip('"').strip("'")
                if val:
                    result = Path(val).expanduser()
            elif unquoted == "--output_user_root" and idx + 1 < len(parts):
                val = parts[idx + 1].strip('"').strip("'")
                if val:
                    result = Path(val).expanduser()
    return result


# (package root relative to the host checkout, label prefix in a host-workspace query, regenerate hint)
MODULE_DEPS_PACKAGES = (
    (".", "//", "python vendor/engrave/tools/gen_module_deps.py --package-root ."),
    ("vendor/engrave", "@engrave//", "python tools/gen_module_deps.py --package-root ."),
)


def run_module_deps(
    py_exe: str,
    root: Path,
    bazel: str,
    startup_flags: Sequence[str],
    query_flags: Sequence[str],
    env: dict[str, str],
    *,
    check: bool,
    cache_dir: Path | None = None,
    host_only: bool = False,
) -> int:
    """Regenerate (or --check) bazel/module_deps.bzl of the host and engine packages through one Bazel server.
    With `cache_dir`, the generator skips the query while BUILD/.bzl inputs and file names are unchanged."""
    generator = root / "vendor/engrave/tools/gen_module_deps.py"
    for package_root, package, hint in MODULE_DEPS_PACKAGES:
        if host_only and package_root != ".":
            continue
        cmd = [
            py_exe,
            str(generator),
            "--package-root",
            str(root / package_root),
            "--package",
            package,
            "--workspace",
            str(root),
            "--bazel",
            bazel,
            "--regenerate-hint",
            hint,
            "--quiet",
            *(f"--startup-arg={flag}" for flag in startup_flags),
            *(f"--query-arg={flag}" for flag in query_flags),
            *(["--check"] if check else []),
            *(["--cache-dir", str(cache_dir)] if cache_dir is not None else []),
        ]
        rc = subprocess.call(cmd, cwd=root, env=env)
        if rc != 0:
            return rc
    return 0


def profile_output_base(root: Path, profile: str) -> Path | None:
    # Keep release on Bazel's default output_base to preserve warm caches and tooling defaults;
    # give non-release profiles dedicated bases so switching profiles keeps analysis caches hot.
    if profile == "release":
        return None
    override = os.environ.get("ENGRAVE_BAZEL_OUTPUT_BASE_ROOT", "").strip()
    if override:
        base_root = Path(override).expanduser().resolve()
    elif (user_root := _bazelrc_output_user_root(Path.home() / ".bazelrc")) is not None:
        base_root = user_root.resolve()
    elif os.name == "nt":
        base_root = (root / "build/.bazel-bases").resolve()
    else:
        base_root = (Path.home() / ".cache/bazel/engrave-profiles").resolve()
    digest = hashlib.sha256(str(root.resolve()).encode("utf-8")).hexdigest()[:8]
    return base_root / f"engrave-{digest}-{profile}"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", choices=PROFILES, default="release")
    parser.add_argument("--build-directory", type=Path)
    parser.add_argument("-j", "--jobs", type=int)
    parser.add_argument("--playback-harness", action="store_true", help="Enable ENGRAVE_PLAYBACK_HARNESS")
    parser.add_argument("--max-disk-cache-mb", type=int, help="Target upper bound in MiB for prune-cache")
    parser.add_argument(
        "--shutdown",
        action="store_true",
        help="Run `bazel shutdown` before pruning so no background server writes to the cache",
    )
    parser.add_argument(
        "action",
        choices=("build", "preload", "compdb", "fetch", "clean", "prune-cache", "module-deps"),
        help="module-deps regenerates bazel/module_deps.bzl of the host and engine (build does this first)",
    )
    parser.add_argument(
        "--check", action="store_true", help="build/module-deps: check generated module deps instead of updating them"
    )
    parser.add_argument(
        "--refresh-deps",
        "--sync-deps",
        dest="refresh_deps",
        action="store_true",
        help="build/module-deps: force an uncached regeneration of generated module deps (cannot combine with --check)",
    )
    parser.add_argument(
        "--host-only", action="store_true", help="Check only host module deps when the engine gate checks its own"
    )
    parser.add_argument("targets", nargs="*")
    args = parser.parse_intermixed_args(argv)

    if args.refresh_deps and args.check:
        parser.error("--refresh-deps/--sync-deps cannot be combined with --check")
    if args.refresh_deps and args.action not in {"build", "module-deps"}:
        parser.error("--refresh-deps/--sync-deps requires build or module-deps")
    if args.host_only and (not args.check or args.action not in {"build", "module-deps"}):
        parser.error("--host-only requires build or module-deps with --check")

    if args.action == "prune-cache":
        if args.max_disk_cache_mb is None or args.max_disk_cache_mb <= 0:
            parser.error("prune-cache requires a positive --max-disk-cache-mb")
        root = Path(__file__).resolve().parents[1]
        pixi_prefix = root / ".pixi/envs/default"
        env = sanitize_bazel_env()
        extra_paths = [pixi_prefix / "Library/bin", pixi_prefix / "bin"]
        env["PATH"] = os.pathsep.join(str(p) for p in extra_paths if p.is_dir()) + os.pathsep + env.get("PATH", "")
        if args.shutdown:
            bazel = find_bazel(pixi_prefix)
            ob = profile_output_base(root, args.profile)
            startup_flags = [f"--output_base={ob}"] if ob is not None else []
            rc = subprocess.call([bazel, *startup_flags, "shutdown"], cwd=root, env=env)
            if rc != 0:
                return rc
        disk_cache = resolve_cache_dir(root, "ENGRAVE_BAZEL_DISK_CACHE", "build/.bazel_disk_cache")
        before_bytes, after_bytes, removed = prune_disk_cache(disk_cache, args.max_disk_cache_mb * MIB)
        print(
            f"Disk cache prune ({disk_cache}): "
            f"{before_bytes / MIB:.1f} MiB -> {after_bytes / MIB:.1f} MiB "
            f"(removed {removed} entries, limit {args.max_disk_cache_mb} MiB)"
        )
        return 0

    root = Path(__file__).resolve().parents[1]
    pixi_prefix = root / ".pixi/envs/default"
    bazel = find_bazel(pixi_prefix)
    ob = profile_output_base(root, args.profile)
    startup_flags = [f"--output_base={ob}"] if ob is not None else []

    repo_cache = resolve_cache_dir(root, "ENGRAVE_BAZEL_REPO_CACHE", "build/.bazel_repo_cache")
    disk_cache = resolve_cache_dir(root, "ENGRAVE_BAZEL_DISK_CACHE", "build/.bazel_disk_cache")
    repo_cache.mkdir(parents=True, exist_ok=True)
    disk_cache.mkdir(parents=True, exist_ok=True)

    out_dir = (root / (args.build_directory or Path("build") / args.profile)).resolve()
    rev = engine_git_revision(root / "vendor/engrave")

    env = sanitize_bazel_env()
    extra_paths = [pixi_prefix / "Library/bin", pixi_prefix / "bin"]
    env["PATH"] = os.pathsep.join(str(p) for p in extra_paths if p.is_dir()) + os.pathsep + env.get("PATH", "")

    common_flags = [
        f"--config={args.profile}",
        f"--repository_cache={repo_cache}",
        "--repo_contents_cache=",
        f"--disk_cache={disk_cache}",
        f"--repo_env=ENGRAVE_GIT_REVISION={rev}",
    ]
    if args.profile == "dist":
        thinlto_cache = (root / "build/.bazel_thinlto_cache").resolve()
        thinlto_cache.mkdir(parents=True, exist_ok=True)
        common_flags.append(f"--repo_env=XCLANG_THINLTO_CACHE={thinlto_cache}")
        if os.name != "nt":
            common_flags.append(f"--sandbox_writable_path={thinlto_cache}")
    if os.name == "nt" and args.profile == "releasedbg":
        # MinGW xclang emits PDBs via -Wl,--pdb= without declaring them in Bazel's pdb_file output group;
        # avoid disk-cache hits on the link step so the sibling PDB is always materialized beside the exe.
        common_flags.append("--modify_execution_info=CppLink=+no-remote-cache")
    if args.playback_harness:
        common_flags.append("--@engrave//bazel:playback_harness=true")

    build_flags = list(common_flags)
    if args.jobs:
        build_flags.append(f"--jobs={args.jobs}")

    if args.action == "clean":
        return subprocess.call([bazel, *startup_flags, "clean"], cwd=root, env=env)

    requested_targets = args.targets or ["all_binaries"]
    labels = resolve_targets(requested_targets)

    if args.action == "fetch":
        return subprocess.call([bazel, *startup_flags, "fetch", *common_flags, *labels], cwd=root, env=env)

    if args.action == "compdb":
        return generate_compdb(bazel, root, env, build_flags, common_flags, labels, out_dir, startup_flags)

    output_groups = (
        "+runtime_dynamic_libraries,+pdb_file"
        if os.name == "nt" and args.profile in ("releasedbg", "debug")
        else "+runtime_dynamic_libraries"
    )

    if args.action == "preload":
        return subprocess.call(
            [
                bazel,
                *startup_flags,
                "build",
                "--nobuild",
                *build_flags,
                f"--output_groups={output_groups}",
                *labels,
            ],
            cwd=root,
            env=env,
        )

    py = pixi_prefix / ("python.exe" if os.name == "nt" else "bin/python")
    py_exe = str(py) if py.is_file() else sys.executable
    query_flags = [
        flag
        for flag in common_flags
        if flag.startswith(("--repository_cache=", "--repo_contents_cache=", "--repo_env="))
    ]
    if args.action == "module-deps":
        return run_module_deps(
            py_exe, root, bazel, startup_flags, query_flags, env, check=args.check, host_only=args.host_only
        )

    rc = subprocess.call(
        [py_exe, str(root / "scripts/check_native_includes.py"), "--engine-source", str(root / "vendor/engrave")],
        cwd=root,
        env=env,
    )
    if rc != 0:
        return rc
    rc = run_module_deps(
        py_exe,
        root,
        bazel,
        startup_flags,
        query_flags,
        env,
        check=args.check,
        host_only=args.host_only,
        cache_dir=None if (args.check or args.refresh_deps) else root / "build/.module_deps_cache",
    )
    if rc != 0:
        return rc

    (root / "build").mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=root / "build", prefix=".bep-", suffix=".json", delete=False) as tf:
        bep_path = Path(tf.name)
    try:
        rc = subprocess.call(
            [
                bazel,
                *startup_flags,
                "build",
                *build_flags,
                f"--output_groups={output_groups}",
                "--nobuild_event_json_file_path_conversion",
                f"--build_event_json_file={bep_path}",
                *labels,
            ],
            cwd=root,
            env=env,
        )
        if rc != 0:
            return rc
        rc = stage_bep_outputs(
            bep_path,
            out_dir,
            expected_binaries=expected_host_outputs(labels),
            stage_sibling_pdbs=(os.name == "nt" and args.profile in ("releasedbg", "debug")),
        )
        if rc != 0:
            return rc
    finally:
        bep_path.unlink(missing_ok=True)

    if "registry_check" in requested_targets:
        ext = ".exe" if os.name == "nt" else ""
        return subprocess.call(
            [
                py_exe,
                str(root / "tests/integration/test_tool_schema.py"),
                "--dump",
                str(out_dir / f"registry_dump{ext}"),
                "--registry-test",
                str(out_dir / f"registry_test{ext}"),
            ],
            cwd=root,
            env=env,
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
