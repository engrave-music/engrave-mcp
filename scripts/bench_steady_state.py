#!/usr/bin/env python3
"""Interleaved A/B steady-state MCP server benchmark harness for engrave-mcp.

Runs balanced counterbalanced AB/BA paired rounds (A, B, B, A, ...) after
optional untimed burn-in pairs against two ``engrave-mcp`` binaries, measuring
cold startup separately from warm steady-state workloads inside a single live
server process per arm:

  * W0_startup: process spawn -> MCP initialize + runtime_info ready latency
  * W1_open_read_close: multi-format open / outline / read_music / query / close
  * W2_edit_checkpoint_loop: checkpoint -> score_edit + score_write_phrase ->
    read_music -> restore_checkpoint -> drop_checkpoint cycles
  * W3_visual_render: SVG / PNG / PDF rendering across two fixtures
  * W4_export_roundtrip: mscz / musicxml / mxl / midi export + reopen + close
  * W5_audio_synthesis: WAV / FLAC / Opus audio synthesis via FluidR3Mono_GM.sf3
  * W6_memory_trajectory: repeated open/edit/SVG-export/close with live OS
    memory sampling at startup, warmup, and iteration checkpoints

Every MCP tool call is verified for ``isError == False`` and
``structuredContent["ok"] == True``; any failure aborts immediately so error
paths are never timed.
"""

from __future__ import annotations

import argparse
import ctypes
import datetime
import hashlib
import importlib
import json
import math
import os
import platform
import queue
import random
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path
from typing import Any

import soundfile
from engrave_testing.golden import describe_mscz, describe_mxl, describe_pdf, normalize_musicxml

REPO_ROOT = Path(__file__).resolve().parents[1]
PROTOCOL_VERSION = "2025-11-25"
BOOTSTRAP_RESAMPLES = 2000
BOOTSTRAP_SEED = 20260417
RPC_TIMEOUT_SECONDS = 300.0
SHUTDOWN_TIMEOUT_SECONDS = 15.0


# ---------------------------------------------------------------------------
# OS process memory, CPU, affinity, and host metadata helpers (stdlib only)
# ---------------------------------------------------------------------------

if sys.platform == "win32":
    from ctypes import wintypes

    PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
    PROCESS_VM_READ = 0x0010

    class _ProcessMemoryCountersEx(ctypes.Structure):
        _fields_ = [
            ("cb", wintypes.DWORD),
            ("PageFaultCount", wintypes.DWORD),
            ("PeakWorkingSetSize", ctypes.c_size_t),
            ("WorkingSetSize", ctypes.c_size_t),
            ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
            ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
            ("PagefileUsage", ctypes.c_size_t),
            ("PeakPagefileUsage", ctypes.c_size_t),
            ("PrivateUsage", ctypes.c_size_t),
        ]

    class _MemoryStatusEx(ctypes.Structure):
        _fields_ = [
            ("dwLength", wintypes.DWORD),
            ("dwMemoryLoad", wintypes.DWORD),
            ("ullTotalPhys", ctypes.c_uint64),
            ("ullAvailPhys", ctypes.c_uint64),
            ("ullTotalPageFile", ctypes.c_uint64),
            ("ullAvailPageFile", ctypes.c_uint64),
            ("ullTotalVirtual", ctypes.c_uint64),
            ("ullAvailVirtual", ctypes.c_uint64),
            ("ullAvailExtendedVirtual", ctypes.c_uint64),
        ]

    _kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    _kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    _kernel32.OpenProcess.restype = wintypes.HANDLE
    _kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    _kernel32.CloseHandle.restype = wintypes.BOOL
    _kernel32.GetProcessTimes.argtypes = [
        wintypes.HANDLE,
        ctypes.POINTER(wintypes.FILETIME),
        ctypes.POINTER(wintypes.FILETIME),
        ctypes.POINTER(wintypes.FILETIME),
        ctypes.POINTER(wintypes.FILETIME),
    ]
    _kernel32.GetProcessTimes.restype = wintypes.BOOL
    _kernel32.GlobalMemoryStatusEx.argtypes = [ctypes.POINTER(_MemoryStatusEx)]
    _kernel32.GlobalMemoryStatusEx.restype = wintypes.BOOL

    _psapi = ctypes.WinDLL("psapi", use_last_error=True)
    _psapi.GetProcessMemoryInfo.argtypes = [
        wintypes.HANDLE,
        ctypes.POINTER(_ProcessMemoryCountersEx),
        wintypes.DWORD,
    ]
    _psapi.GetProcessMemoryInfo.restype = wintypes.BOOL

    def _filetime_to_ms(ft: wintypes.FILETIME) -> float:
        ticks_100ns = (int(ft.dwHighDateTime) << 32) | int(ft.dwLowDateTime)
        return ticks_100ns / 10_000.0


def _open_win_process_handle(pid: int) -> int | None:
    if sys.platform != "win32":
        return None
    handle = _kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, False, pid)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    return int(handle)


def _close_win_process_handle(handle: int | None) -> None:
    if sys.platform == "win32" and handle:
        _kernel32.CloseHandle(wintypes.HANDLE(handle))


def _sample_windows_memory(handle: int) -> dict[str, int]:
    counters = _ProcessMemoryCountersEx()
    counters.cb = ctypes.sizeof(counters)
    if not _psapi.GetProcessMemoryInfo(wintypes.HANDLE(handle), ctypes.byref(counters), counters.cb):
        raise ctypes.WinError(ctypes.get_last_error())
    return {
        "rss_bytes": int(counters.WorkingSetSize),
        "peak_rss_bytes": int(counters.PeakWorkingSetSize),
        "private_bytes": int(counters.PrivateUsage),
        "working_set_bytes": int(counters.WorkingSetSize),
        "peak_working_set_bytes": int(counters.PeakWorkingSetSize),
        "private_usage_bytes": int(counters.PrivateUsage),
        "pagefile_usage_bytes": int(counters.PagefileUsage),
        "peak_pagefile_usage_bytes": int(counters.PeakPagefileUsage),
        "page_fault_count": int(counters.PageFaultCount),
    }


def _sample_windows_times(handle: int) -> dict[str, float]:
    creation = wintypes.FILETIME()
    exit_t = wintypes.FILETIME()
    kernel = wintypes.FILETIME()
    user = wintypes.FILETIME()
    if not _kernel32.GetProcessTimes(
        wintypes.HANDLE(handle),
        ctypes.byref(creation),
        ctypes.byref(exit_t),
        ctypes.byref(kernel),
        ctypes.byref(user),
    ):
        raise ctypes.WinError(ctypes.get_last_error())
    user_ms = _filetime_to_ms(user)
    kernel_ms = _filetime_to_ms(kernel)
    return {
        "user_cpu_ms": user_ms,
        "kernel_cpu_ms": kernel_ms,
        "total_cpu_ms": user_ms + kernel_ms,
    }


def _parse_proc_kb_file(path: Path) -> dict[str, int]:
    values: dict[str, int] = {}
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if ":" not in line:
            continue
        key, rest = line.split(":", 1)
        parts = rest.strip().split()
        if not parts:
            continue
        try:
            amount = int(parts[0])
        except ValueError:
            continue
        unit = parts[1].lower() if len(parts) > 1 else ""
        if unit == "kb":
            values[key.strip()] = amount * 1024
        else:
            values[key.strip()] = amount
    return values


def _sample_linux_memory(pid: int) -> dict[str, int | None]:
    status = _parse_proc_kb_file(Path(f"/proc/{pid}/status"))
    vm_rss = status.get("VmRSS")
    vm_hwm = status.get("VmHWM")
    rss_anon = status.get("RssAnon")
    rss_file = status.get("RssFile")
    vm_size = status.get("VmSize")
    if vm_rss is None or vm_hwm is None:
        raise RuntimeError(f"Failed to read VmRSS/VmHWM from /proc/{pid}/status")

    pss: int | None = None
    private_dirty: int | None = None
    private_clean: int | None = None
    smaps_path = Path(f"/proc/{pid}/smaps_rollup")
    try:
        smaps = _parse_proc_kb_file(smaps_path)
        pss = smaps.get("Pss")
        private_dirty = smaps.get("Private_Dirty")
        private_clean = smaps.get("Private_Clean")
    except OSError:
        pass

    return {
        "rss_bytes": vm_rss,
        "peak_rss_bytes": vm_hwm,
        "private_bytes": rss_anon if rss_anon is not None else private_dirty,
        "vm_rss_bytes": vm_rss,
        "vm_hwm_bytes": vm_hwm,
        "rss_anon_bytes": rss_anon,
        "rss_file_bytes": rss_file,
        "vm_size_bytes": vm_size,
        "pss_bytes": pss,
        "private_dirty_bytes": private_dirty,
        "private_clean_bytes": private_clean,
    }


def sample_process_memory(pid: int, win_handle: int | None) -> dict[str, int | None]:
    if sys.platform == "win32":
        if win_handle is None:
            raise RuntimeError("Missing Windows process handle for memory sampling")
        return _sample_windows_memory(win_handle)
    return _sample_linux_memory(pid)


def parse_cpu_list(spec: str) -> list[int]:
    cpus: set[int] = set()
    for part in spec.split(","):
        token = part.strip()
        if not token:
            continue
        if "-" in token:
            bounds = token.split("-", 1)
            lo = int(bounds[0].strip())
            hi = int(bounds[1].strip())
            if lo < 0 or hi < lo:
                raise ValueError(f"Invalid CPU range: {token!r}")
            cpus.update(range(lo, hi + 1))
        else:
            idx = int(token)
            if idx < 0:
                raise ValueError(f"Invalid CPU index: {token!r}")
            cpus.add(idx)
    if not cpus:
        raise ValueError(f"Empty CPU list: {spec!r}")
    return sorted(cpus)


def _cpu_model_name() -> str:
    if sys.platform == "win32":
        try:
            import winreg

            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"HARDWARE\DESCRIPTION\System\CentralProcessor\0") as key:
                value, _ = winreg.QueryValueEx(key, "ProcessorNameString")
                return str(value).strip()
        except OSError:
            pass
    elif Path("/proc/cpuinfo").is_file():
        for line in Path("/proc/cpuinfo").read_text(encoding="utf-8", errors="replace").splitlines():
            if line.lower().startswith("model name"):
                _, val = line.split(":", 1)
                return val.strip()
    return platform.processor() or "unknown"


def _total_ram_bytes() -> int | None:
    if sys.platform == "win32":
        status = _MemoryStatusEx()
        status.dwLength = ctypes.sizeof(status)
        if _kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
            return int(status.ullTotalPhys)
        return None
    meminfo = Path("/proc/meminfo")
    if meminfo.is_file():
        parsed = _parse_proc_kb_file(meminfo)
        return parsed.get("MemTotal")
    return None


def _git_info(repo_dir: Path) -> dict[str, Any]:
    if not repo_dir.exists():
        return {"commit": None, "dirty": None}
    try:
        commit = subprocess.check_output(
            ["git", "rev-parse", "HEAD"],
            cwd=repo_dir,
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
        status = subprocess.check_output(
            ["git", "status", "--porcelain"],
            cwd=repo_dir,
            text=True,
            stderr=subprocess.DEVNULL,
        )
        return {"commit": commit, "dirty": bool(status.strip())}
    except (OSError, subprocess.CalledProcessError):
        return {"commit": None, "dirty": None}


def _file_sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _binary_version(binary: Path) -> str:
    try:
        out = subprocess.check_output(
            [str(binary), "--version"],
            text=True,
            stderr=subprocess.STDOUT,
            timeout=15,
        )
        return out.strip()
    except (OSError, subprocess.SubprocessError) as exc:
        return f"<error: {exc}>"


def _binary_metadata(binary: Path, label: str, commit: str | None) -> dict[str, Any]:
    version = _binary_version(binary)
    # Only a stamp on the host version line identifies this executable. An
    # engine revision, or the HEAD of a surrounding checkout, has another meaning.
    if commit is None:
        stamp = re.match(r"engrave-mcp [^\s+]+(?:\+g(?:it\.)?|[ (]+commit[=:\s]+)([0-9a-fA-F]{7,40})\b", version)
        if stamp:
            commit = stamp[1]
    return {
        "label": label,
        "path": str(binary),
        "commit": commit,
        "size_bytes": binary.stat().st_size,
        "sha256": _file_sha256(binary),
        "version": version,
    }


# ---------------------------------------------------------------------------
# MCP stdio client
# ---------------------------------------------------------------------------


class McpBenchSession:
    """One live warm engrave-mcp child process over NDJSON stdio."""

    def __init__(
        self,
        binary: Path,
        assets: Path,
        soundfont: Path,
        stderr_path: Path,
        pin_cpus: list[int] | None = None,
    ) -> None:
        self.binary = binary.resolve()
        self.assets = assets.resolve()
        self.soundfont = soundfont.resolve()
        self.stderr_path = stderr_path
        self.pin_cpus = pin_cpus

        self._stderr_file = stderr_path.open("w", encoding="utf-8")
        self._win_handle: int | None = None
        self._next_id = 0
        self._queue: queue.Queue[dict[str, Any]] = queue.Queue()
        self._pending: dict[int, dict[str, Any]] = {}
        self._reader_thread: threading.Thread | None = None
        self._closed = False
        self.total_tool_calls = 0
        self.ok_tool_calls = 0

        cmd = [
            str(self.binary),
            "--resources",
            str(self.assets),
            "--soundfont",
            str(self.soundfont),
        ]
        popen_kwargs: dict[str, Any] = {
            "stdin": subprocess.PIPE,
            "stdout": subprocess.PIPE,
            "stderr": self._stderr_file,
            "bufsize": -1,
        }
        if pin_cpus is not None:
            if sys.platform == "win32" or not hasattr(os, "sched_setaffinity"):
                raise RuntimeError("--pin-cpus requires Linux with os.sched_setaffinity")
            cpu_set = set(pin_cpus)

            def _apply_affinity() -> None:
                os.sched_setaffinity(0, cpu_set)

            popen_kwargs["preexec_fn"] = _apply_affinity

        self.spawn_ns = time.perf_counter_ns()
        self.proc = subprocess.Popen(cmd, **popen_kwargs)
        self._win_handle = _open_win_process_handle(self.proc.pid)

        assert self.proc.stdout is not None
        assert self.proc.stdin is not None

        def _reader_loop() -> None:
            assert self.proc.stdout is not None
            try:
                for raw_line in self.proc.stdout:
                    line = raw_line.decode("utf-8", errors="replace").strip()
                    if not line:
                        continue
                    try:
                        msg = json.loads(line)
                    except json.JSONDecodeError as exc:
                        self._queue.put({"_transport_error": f"malformed JSON from server: {exc}: {line[:200]}"})
                        return
                    self._queue.put(msg)
            finally:
                self._queue.put({"_eof": True})

        self._reader_thread = threading.Thread(target=_reader_loop, daemon=True)
        self._reader_thread.start()

    def _stderr_tail(self, limit: int = 2000) -> str:
        try:
            self._stderr_file.flush()
            text = self.stderr_path.read_text(encoding="utf-8", errors="replace")
            return text[-limit:]
        except OSError:
            return ""

    def send_raw(self, method: str, params: dict[str, Any], *, notification: bool = False) -> int:
        assert self.proc.stdin is not None
        msg: dict[str, Any] = {"jsonrpc": "2.0", "method": method, "params": params}
        req_id = 0
        if not notification:
            self._next_id += 1
            req_id = self._next_id
            msg["id"] = req_id
        payload = (json.dumps(msg, separators=(",", ":")) + "\n").encode("utf-8")
        self.proc.stdin.write(payload)
        self.proc.stdin.flush()
        return req_id

    def receive(self, req_id: int) -> dict[str, Any]:
        if req_id in self._pending:
            return self._pending.pop(req_id)
        deadline = time.monotonic() + RPC_TIMEOUT_SECONDS
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError(
                    f"Timed out waiting {RPC_TIMEOUT_SECONDS}s for response id={req_id}; stderr={self._stderr_tail()}"
                )
            try:
                msg = self._queue.get(timeout=remaining)
            except queue.Empty as exc:
                raise TimeoutError(
                    f"Timed out waiting {RPC_TIMEOUT_SECONDS}s for response id={req_id}; stderr={self._stderr_tail()}"
                ) from exc
            if msg.get("_transport_error"):
                raise RuntimeError(f"Transport error: {msg['_transport_error']}; stderr={self._stderr_tail()}")
            if msg.get("_eof"):
                raise RuntimeError(
                    f"Server exited unexpectedly before replying to id={req_id}; "
                    f"poll={self.proc.poll()}; stderr={self._stderr_tail()}"
                )
            if msg.get("id") == req_id:
                return msg
            if "id" in msg and isinstance(msg["id"], int):
                self._pending[msg["id"]] = msg

    def rpc(self, method: str, params: dict[str, Any]) -> dict[str, Any]:
        req_id = self.send_raw(method, params, notification=False)
        return self.receive(req_id)

    def initialize(self) -> tuple[dict[str, Any], float]:
        resp = self.rpc(
            "initialize",
            {
                "protocolVersion": PROTOCOL_VERSION,
                "capabilities": {},
                "clientInfo": {"name": "bench_steady_state", "version": "1"},
            },
        )
        if "error" in resp or "result" not in resp:
            raise RuntimeError(f"MCP initialize failed: {resp}; stderr={self._stderr_tail()}")
        result = resp["result"]
        server_info = result.get("serverInfo")
        if not isinstance(server_info, dict) or server_info.get("name") != "engrave-mcp":
            raise RuntimeError(f"Unexpected MCP serverInfo: {result}")
        self.send_raw("notifications/initialized", {}, notification=True)
        elapsed_ms = (time.perf_counter_ns() - self.spawn_ns) / 1e6
        return result, elapsed_ms

    def call_tool(self, name: str, arguments: dict[str, Any]) -> tuple[dict[str, Any], float]:
        self.total_tool_calls += 1
        t0 = time.perf_counter_ns()
        resp = self.rpc("tools/call", {"name": name, "arguments": arguments})
        elapsed_ms = (time.perf_counter_ns() - t0) / 1e6

        if "error" in resp or "result" not in resp:
            raise RuntimeError(f"JSON-RPC error calling {name}({arguments}): {resp}; stderr={self._stderr_tail()}")
        result = resp["result"]
        if not isinstance(result, dict):
            raise RuntimeError(f"Malformed tools/call result for {name}: {resp}")
        if result.get("isError"):
            raise RuntimeError(
                f"Tool {name} returned isError=True for args={arguments}: {result}; stderr={self._stderr_tail()}"
            )
        structured = result.get("structuredContent")
        if not isinstance(structured, dict) or structured.get("ok") is not True:
            raise RuntimeError(
                f"Tool {name} did not return ok=true for args={arguments}: {structured}; stderr={self._stderr_tail()}"
            )
        self.ok_tool_calls += 1
        return structured, elapsed_ms

    def sample_memory(self) -> dict[str, int | None]:
        return sample_process_memory(self.proc.pid, self._win_handle)

    def close(self) -> dict[str, Any]:
        if self._closed:
            return {}
        self._closed = True
        pre_exit_mem: dict[str, int | None] | None = None
        try:
            pre_exit_mem = self.sample_memory()
        except Exception:
            pre_exit_mem = None

        try:
            if self.proc.stdin and not self.proc.stdin.closed:
                self.proc.stdin.close()
        except OSError:
            pass

        if self._reader_thread is not None:
            self._reader_thread.join(timeout=SHUTDOWN_TIMEOUT_SECONDS)

        exit_stats: dict[str, Any] = {}
        try:
            if sys.platform == "win32":
                rc = self.proc.wait(timeout=SHUTDOWN_TIMEOUT_SECONDS)
                if self._win_handle is not None:
                    exit_stats.update(_sample_windows_times(self._win_handle))
                    post_mem = _sample_windows_memory(self._win_handle)
                    exit_stats["peak_rss_bytes"] = post_mem["peak_working_set_bytes"]
                    exit_stats["peak_working_set_bytes"] = post_mem["peak_working_set_bytes"]
                    exit_stats["peak_pagefile_usage_bytes"] = post_mem["peak_pagefile_usage_bytes"]
                    exit_stats["page_fault_count"] = post_mem["page_fault_count"]
            else:
                waited_pid, status, rusage, timed_out = self._wait4_bounded(SHUTDOWN_TIMEOUT_SECONDS)
                if waited_pid == 0 or rusage is None:
                    raise RuntimeError(
                        f"engrave-mcp (pid={self.proc.pid}) failed to exit after SIGTERM+SIGKILL; "
                        f"stderr={self._stderr_tail()}"
                    )
                rc = os.waitstatus_to_exitcode(status)
                self.proc.returncode = rc
                user_ms = rusage.ru_utime * 1000.0
                kernel_ms = rusage.ru_stime * 1000.0
                max_rss_bytes = int(rusage.ru_maxrss) * 1024
                exit_stats.update(
                    {
                        "user_cpu_ms": user_ms,
                        "kernel_cpu_ms": kernel_ms,
                        "total_cpu_ms": user_ms + kernel_ms,
                        "max_rss_bytes": max_rss_bytes,
                        "peak_rss_bytes": max_rss_bytes,
                        "minflt": int(rusage.ru_minflt),
                        "majflt": int(rusage.ru_majflt),
                    }
                )
                if timed_out:
                    raise RuntimeError(
                        f"engrave-mcp (pid={self.proc.pid}) hung on shutdown "
                        f"(>{SHUTDOWN_TIMEOUT_SECONDS:.1f}s), reaped with code {rc}; stderr={self._stderr_tail()}"
                    )
            if rc != 0:
                raise RuntimeError(f"engrave-mcp exited with code {rc}; stderr={self._stderr_tail()}")
        finally:
            if self.proc.poll() is None:
                self.proc.kill()
                self.proc.wait(timeout=10.0)
            _close_win_process_handle(self._win_handle)
            self._win_handle = None
            self._stderr_file.close()

        exit_stats["pre_exit_memory"] = pre_exit_mem
        exit_stats["stderr_bytes"] = self.stderr_path.stat().st_size if self.stderr_path.exists() else 0
        return exit_stats

    def _wait4_bounded(self, timeout_s: float) -> tuple[int, int, Any, bool]:
        """Reap the child process with os.wait4(WNOHANG), escalating on timeout."""
        deadline = time.monotonic() + timeout_s
        waited_pid = 0
        status = 0
        rusage: Any = None
        while True:
            waited_pid, status, rusage = os.wait4(self.proc.pid, os.WNOHANG)
            if waited_pid != 0 or time.monotonic() >= deadline:
                break
            time.sleep(0.01)

        if waited_pid != 0:
            return waited_pid, status, rusage, False

        self.proc.terminate()
        term_deadline = time.monotonic() + 5.0
        while time.monotonic() < term_deadline:
            waited_pid, status, rusage = os.wait4(self.proc.pid, os.WNOHANG)
            if waited_pid != 0:
                return waited_pid, status, rusage, True
            time.sleep(0.01)

        self.proc.kill()
        kill_deadline = time.monotonic() + 5.0
        while time.monotonic() < kill_deadline:
            waited_pid, status, rusage = os.wait4(self.proc.pid, os.WNOHANG)
            if waited_pid != 0:
                return waited_pid, status, rusage, True
            time.sleep(0.01)

        return 0, 0, None, True

    def abort(self) -> None:
        if self._closed:
            return
        self._closed = True
        try:
            if self.proc.poll() is None:
                self.proc.kill()
                self.proc.wait(timeout=10.0)
        finally:
            _close_win_process_handle(self._win_handle)
            self._win_handle = None
            try:
                self._stderr_file.close()
            except OSError:
                pass


# ---------------------------------------------------------------------------
# Fixture resolution & scratch helpers
# ---------------------------------------------------------------------------


def _resolve_fixture(name: str, candidates: list[Path]) -> Path:
    for candidate in candidates:
        if candidate.is_file():
            return candidate.resolve()
    searched = ", ".join(str(c) for c in candidates)
    raise FileNotFoundError(f"Required benchmark fixture {name!r} not found. Searched: {searched}")


def resolve_fixtures(inputs_dir: Path) -> dict[str, Path]:
    root = inputs_dir.resolve()
    mnx_candidates = [
        root / "graceArps.mnx",
        root / "golden/graceArps.mnx",
        root / "project_examples/graceArps.mnx",
    ]
    if len(root.parents) >= 3:
        mnx_candidates.append(root.parents[2] / "src/importexport/mnx/tests/data/project_examples/graceArps.mnx")
    mnx_candidates.append(REPO_ROOT / "vendor/engrave/src/importexport/mnx/tests/data/project_examples/graceArps.mnx")

    return {
        "evening.musicxml": _resolve_fixture("evening.musicxml", [root / "evening.musicxml"]),
        "chordline_path.mscx": _resolve_fixture(
            "chordline_path.mscx",
            [root / "golden/chordline_path.mscx", root / "chordline_path.mscx"],
        ),
        "bend.gp": _resolve_fixture(
            "bend.gp",
            [root / "golden/bend.gp", root / "bend.gp"],
        ),
        "bends.mid": _resolve_fixture(
            "bends.mid",
            [root / "golden/bends.mid", root / "bends.mid"],
        ),
        "graceArps.mnx": _resolve_fixture("graceArps.mnx", mnx_candidates),
        "layout_elements.mscx": _resolve_fixture(
            "layout_elements.mscx",
            [root / "golden/layout_elements.mscx", root / "layout_elements.mscx"],
        ),
        "hairpins_and_repeats.mscx": _resolve_fixture(
            "hairpins_and_repeats.mscx",
            [root / "golden/hairpins_and_repeats.mscx", root / "hairpins_and_repeats.mscx"],
        ),
    }


def _reset_dir(path: Path) -> Path:
    if path.exists():
        shutil.rmtree(path)
    path.mkdir(parents=True, exist_ok=True)
    return path


def _artifact_signature(path: Path) -> Any:
    # The engine golden readers remove volatile archive IDs and PDF timestamps.
    suffix = path.suffix.lower()
    if suffix == ".pdf":
        return describe_pdf(path)
    if suffix == ".mscz":
        return describe_mscz(path)
    if suffix == ".mxl":
        return describe_mxl(path)
    if suffix == ".musicxml":
        return hashlib.sha256(normalize_musicxml(path.read_text(encoding="utf-8")).encode()).hexdigest()
    if suffix in {".wav", ".flac", ".opus"}:
        # Container serial numbers and encoder bytes can differ across processes.
        pcm = hashlib.sha256()
        with soundfile.SoundFile(path) as stream:
            for block in stream.blocks(blocksize=65536, dtype="float32"):
                pcm.update(block.tobytes())
            return [stream.format, stream.subtype, stream.samplerate, stream.channels, stream.frames, pcm.hexdigest()]
    return _file_sha256(path)


def _verify_export_artifacts(
    payload: dict[str, Any],
    label: str,
    *,
    expected_path: Path,
    is_dir: bool,
) -> dict[str, Any]:
    artifacts = payload.get("artifacts")
    if not isinstance(artifacts, list) or not artifacts:
        raise RuntimeError(f"{label}: score_export returned no artifacts: {payload}")
    expected_resolved = expected_path.resolve()
    if not is_dir and len(artifacts) != 1:
        raise RuntimeError(
            f"{label}: expected 1 artifact for single-file export at {expected_resolved}, "
            f"got {len(artifacts)}: {payload}"
        )
    total_size = 0
    seen_paths: set[Path] = set()
    signatures = {}
    for art in artifacts:
        art_path = Path(art["path"]).resolve()
        reported_size = int(art["size"])
        if is_dir:
            if not art_path.is_relative_to(expected_resolved) or art_path == expected_resolved:
                raise RuntimeError(
                    f"{label}: exported artifact {art_path} is outside expected directory {expected_resolved}"
                )
        elif art_path != expected_resolved:
            raise RuntimeError(
                f"{label}: exported artifact path mismatch: got {art_path}, expected {expected_resolved}"
            )
        if art_path in seen_paths:
            raise RuntimeError(f"{label}: duplicate exported artifact path: {art_path}")
        seen_paths.add(art_path)
        if not art_path.is_file():
            raise RuntimeError(f"{label}: exported artifact missing on disk: {art_path}")
        disk_size = art_path.stat().st_size
        if disk_size <= 0 or disk_size != reported_size:
            raise RuntimeError(f"{label}: artifact size mismatch for {art_path}: disk={disk_size} api={reported_size}")
        total_size += disk_size
        name = art_path.relative_to(expected_resolved).as_posix() if is_dir else "file"
        signatures[name] = _artifact_signature(art_path)
    return {"count": len(artifacts), "total_size_bytes": total_size, "signatures": signatures}


def _record_export_artifact(
    store: dict[str, dict[str, Any]],
    key: str,
    info: dict[str, Any],
) -> None:
    prev = store.get(key)
    if prev is not None and prev["count"] != info["count"]:
        raise RuntimeError(
            f"{key}: non-deterministic artifact count across loops within session: "
            f"first={prev['count']} vs later={info['count']}"
        )
    store[key] = info


def _assert_round_artifact_parity(
    arm_a: dict[str, Any],
    arm_b: dict[str, Any],
    round_label: str,
) -> None:
    arts_a = arm_a["export_artifacts"]
    arts_b = arm_b["export_artifacts"]
    if arts_a.keys() != arts_b.keys():
        raise RuntimeError(f"{round_label}: export artifact key mismatch: A={sorted(arts_a)} vs B={sorted(arts_b)}")
    for key, a in arts_a.items():
        b = arts_b[key]
        # These formats contain volatile compressed metadata. Compare normalized
        # content for them, and require exact on-disk size for the other formats.
        fields = ["count", "signatures"]
        if key.rsplit(".", 1)[-1] not in {"pdf", "mscz", "mxl", "musicxml"}:
            fields.insert(1, "total_size_bytes")
        for field in fields:
            if field not in a or field not in b or a[field] != b[field]:
                raise RuntimeError(f"{round_label}: {key} artifact {field} mismatch")


# ---------------------------------------------------------------------------
# Workloads inside one warm server session
# ---------------------------------------------------------------------------


def loop_counts_for_mode(quick: bool) -> dict[str, Any]:
    if quick:
        return {
            "w1_loops": 1,
            "w2_cycles": 2,
            "w3_loops": 1,
            "w4_loops": 1,
            "w5_loops": 1,
            "w6_iters": 5,
            "w6_sample_iters": [1, 5],
        }
    return {
        "w1_loops": 3,
        "w2_cycles": 10,
        "w3_loops": 3,
        "w4_loops": 3,
        "w5_loops": 2,
        "w6_iters": 15,
        "w6_sample_iters": [1, 5, 10, 15],
    }


def run_arm_session(
    *,
    binary: Path,
    assets: Path,
    soundfont: Path,
    fixtures: dict[str, Path],
    counts: dict[str, Any],
    pin_cpus: list[int] | None,
) -> dict[str, Any]:
    with tempfile.TemporaryDirectory(prefix="engrave-bench-") as tmp_root_str:
        tmp_root = Path(tmp_root_str)
        stderr_path = tmp_root / "stderr.log"
        scratch = tmp_root / "scratch"
        scratch.mkdir()

        session = McpBenchSession(
            binary=binary,
            assets=assets,
            soundfont=soundfont,
            stderr_path=stderr_path,
            pin_cpus=pin_cpus,
        )
        metrics: dict[str, float] = {}
        memory_trajectory: dict[str, dict[str, int | None]] = {}
        export_artifacts: dict[str, dict[str, Any]] = {}

        try:
            # ------------------------------------------------------------------
            # W0_startup: spawn -> initialize + runtime_info ready latency
            # ------------------------------------------------------------------
            _, spawn_to_init_ms = session.initialize()
            _, runtime_info_ms = session.call_tool("runtime_info", {})
            w0_total_ms = (time.perf_counter_ns() - session.spawn_ns) / 1e6
            metrics["w0.spawn_to_initialize_ms"] = spawn_to_init_ms
            metrics["w0.runtime_info_ms"] = runtime_info_ms
            metrics["w0.total_ms"] = w0_total_ms
            memory_trajectory["startup"] = session.sample_memory()

            # ------------------------------------------------------------------
            # Warmup pass (untimed in steady-state stats): warm layout, fonts,
            # SVG backend, and SoundFont synthesizer inside the live server.
            # ------------------------------------------------------------------
            warmup_t0 = time.perf_counter_ns()
            warm_dir = _reset_dir(scratch / "warmup")
            warm_open, _ = session.call_tool("score_open", {"path": str(fixtures["evening.musicxml"])})
            warm_doc = warm_open["document"]
            session.call_tool("score_outline", {"document": warm_doc})
            session.call_tool("score_read_music", {"document": warm_doc, "measure": 1, "count": 4})
            session.call_tool(
                "score_query",
                {"document": warm_doc, "mode": "elements", "query": {"types": ["Note"]}},
            )
            warm_svg_dir = _reset_dir(warm_dir / "svg")
            warm_svg, _ = session.call_tool(
                "score_export",
                {
                    "document": warm_doc,
                    "format": "svg",
                    "path": str(warm_svg_dir),
                    "options": {"first_page": 0, "last_page": 0},
                },
            )
            _verify_export_artifacts(warm_svg, "warmup.svg", expected_path=warm_svg_dir, is_dir=True)
            session.call_tool("score_close", {"document": warm_doc})

            warm_audio_doc_res, _ = session.call_tool("score_create", {"template_id": "Treble_Clef"})
            warm_audio_doc = warm_audio_doc_res["document"]
            session.call_tool(
                "score_write_phrase",
                {
                    "document": warm_audio_doc,
                    "lanes": [{"measure": 1, "staff": 1, "voice": 1, "content": "C4:q D4:q E4:q F4:q"}],
                },
            )
            warm_wav_path = warm_dir / "warm.wav"
            warm_wav, _ = session.call_tool(
                "score_export",
                {"document": warm_audio_doc, "format": "wav", "path": str(warm_wav_path)},
            )
            _verify_export_artifacts(warm_wav, "warmup.wav", expected_path=warm_wav_path, is_dir=False)
            session.call_tool("score_close", {"document": warm_audio_doc})
            shutil.rmtree(warm_dir)
            metrics["warmup.total_ms"] = (time.perf_counter_ns() - warmup_t0) / 1e6
            memory_trajectory["warmup"] = session.sample_memory()

            steady_t0 = time.perf_counter_ns()

            # ------------------------------------------------------------------
            # W1_open_read_close: N loops x 5 formats
            # ------------------------------------------------------------------
            w1_formats = [
                ("evening_musicxml", fixtures["evening.musicxml"]),
                ("chordline_path_mscx", fixtures["chordline_path.mscx"]),
                ("bend_gp", fixtures["bend.gp"]),
                ("bends_mid", fixtures["bends.mid"]),
                ("grace_arps_mnx", fixtures["graceArps.mnx"]),
            ]
            w1_loops = int(counts["w1_loops"])
            w1_step_totals: dict[str, float] = {
                "score_open": 0.0,
                "score_outline": 0.0,
                "score_read_music": 0.0,
                "score_query": 0.0,
                "score_close": 0.0,
            }
            w1_fmt_totals: dict[str, dict[str, float]] = {
                fmt_key: {
                    "score_open": 0.0,
                    "score_outline": 0.0,
                    "score_read_music": 0.0,
                    "score_query": 0.0,
                    "score_close": 0.0,
                    "total": 0.0,
                }
                for fmt_key, _ in w1_formats
            }
            for _ in range(w1_loops):
                for fmt_key, fx_path in w1_formats:
                    opened, t_open = session.call_tool("score_open", {"path": str(fx_path)})
                    doc = opened["document"]
                    outline, t_outline = session.call_tool("score_outline", {"document": doc})
                    bar_count = int(outline["outline"]["measure_count"])
                    read_count = max(1, min(8, bar_count))
                    _, t_read = session.call_tool(
                        "score_read_music",
                        {"document": doc, "measure": 1, "count": read_count},
                    )
                    _, t_query = session.call_tool(
                        "score_query",
                        {"document": doc, "mode": "elements", "query": {"types": ["Note"]}},
                    )
                    _, t_close = session.call_tool("score_close", {"document": doc})

                    w1_step_totals["score_open"] += t_open
                    w1_step_totals["score_outline"] += t_outline
                    w1_step_totals["score_read_music"] += t_read
                    w1_step_totals["score_query"] += t_query
                    w1_step_totals["score_close"] += t_close

                    ft = w1_fmt_totals[fmt_key]
                    ft["score_open"] += t_open
                    ft["score_outline"] += t_outline
                    ft["score_read_music"] += t_read
                    ft["score_query"] += t_query
                    ft["score_close"] += t_close
                    ft["total"] += t_open + t_outline + t_read + t_query + t_close
            w1_total_ms = sum(w1_step_totals.values())
            metrics["w1.total_ms"] = w1_total_ms
            metrics["w1.per_loop_ms"] = w1_total_ms / w1_loops
            for step_name, val in w1_step_totals.items():
                metrics[f"w1.step.{step_name}_ms"] = val / w1_loops
            for fmt_key, ft in w1_fmt_totals.items():
                metrics[f"w1.format.{fmt_key}.total_ms"] = ft["total"] / w1_loops
                for step_name in ("score_open", "score_outline", "score_read_music", "score_query", "score_close"):
                    metrics[f"w1.format.{fmt_key}.{step_name}_ms"] = ft[step_name] / w1_loops

            # ------------------------------------------------------------------
            # W2_edit_checkpoint_loop: open evening once, N edit/restore cycles
            # ------------------------------------------------------------------
            w2_cycles = int(counts["w2_cycles"])
            w2_steps = {
                "checkpoint": 0.0,
                "score_edit": 0.0,
                "score_write_phrase": 0.0,
                "score_read_music": 0.0,
                "restore_checkpoint": 0.0,
                "drop_checkpoint": 0.0,
            }
            w2_open, w2_open_ms = session.call_tool("score_open", {"path": str(fixtures["evening.musicxml"])})
            w2_doc = w2_open["document"]
            for cycle_idx in range(w2_cycles):
                cp_name = f"bench_cp_{cycle_idx}"
                _, t_cp = session.call_tool("checkpoint", {"document": w2_doc, "name": cp_name})
                _, t_edit = session.call_tool(
                    "score_edit",
                    {
                        "document": w2_doc,
                        "ops": [
                            {"op": "set_key_sig", "measure": 2, "staff": 1, "key": 2},
                            {
                                "op": "add_text",
                                "at": {"measure": 1, "offset": "0", "staff": 1, "voice": 1},
                                "style": "staff",
                                "text": "dolce",
                            },
                            {"op": "set_repeat_barlines", "measure": 2, "start": True},
                            {"op": "set_style", "style": "pageWidth", "value": 8.5},
                        ],
                    },
                )
                _, t_phrase = session.call_tool(
                    "score_write_phrase",
                    {
                        "document": w2_doc,
                        "lanes": [{"measure": 1, "staff": 1, "voice": 1, "content": "D5:q F5:e G5:e A5:h"}],
                    },
                )
                _, t_read = session.call_tool("score_read_music", {"document": w2_doc, "measure": 1, "count": 4})
                _, t_restore = session.call_tool("restore_checkpoint", {"document": w2_doc, "name": cp_name})
                _, t_drop = session.call_tool("drop_checkpoint", {"document": w2_doc, "name": cp_name})

                w2_steps["checkpoint"] += t_cp
                w2_steps["score_edit"] += t_edit
                w2_steps["score_write_phrase"] += t_phrase
                w2_steps["score_read_music"] += t_read
                w2_steps["restore_checkpoint"] += t_restore
                w2_steps["drop_checkpoint"] += t_drop
            w2_cycles_ms = sum(w2_steps.values())
            _, w2_close_ms = session.call_tool("score_close", {"document": w2_doc})
            w2_total_ms = w2_open_ms + w2_cycles_ms + w2_close_ms

            metrics["w2.total_ms"] = w2_total_ms
            metrics["w2.open_ms"] = w2_open_ms
            metrics["w2.close_ms"] = w2_close_ms
            metrics["w2.cycles_total_ms"] = w2_cycles_ms
            metrics["w2.per_cycle_ms"] = w2_cycles_ms / w2_cycles
            for step_name, val in w2_steps.items():
                metrics[f"w2.step.{step_name}_ms"] = val / w2_cycles

            # ------------------------------------------------------------------
            # W3_visual_render: evening + layout_elements, N loops of svg/png/pdf
            # ------------------------------------------------------------------
            w3_loops = int(counts["w3_loops"])
            w3_fixtures = [
                ("evening_musicxml", fixtures["evening.musicxml"]),
                ("layout_elements_mscx", fixtures["layout_elements.mscx"]),
            ]
            w3_fmt_totals = {"svg": 0.0, "png": 0.0, "pdf": 0.0}
            w3_fx_totals: dict[str, dict[str, float]] = {
                fx_key: {"svg": 0.0, "png": 0.0, "pdf": 0.0} for fx_key, _ in w3_fixtures
            }
            w3_open_ms = 0.0
            w3_close_ms = 0.0
            w3_docs: list[tuple[str, str]] = []
            for fx_key, fx_path in w3_fixtures:
                opened, dt_open = session.call_tool("score_open", {"path": str(fx_path)})
                w3_open_ms += dt_open
                w3_docs.append((fx_key, opened["document"]))

            for loop_idx in range(w3_loops):
                loop_dir = _reset_dir(scratch / "w3")
                for fx_key, doc in w3_docs:
                    for fmt in ("svg", "png", "pdf"):
                        is_dir = fmt != "pdf"
                        if is_dir:
                            target = _reset_dir(loop_dir / f"{fx_key}_{fmt}_{loop_idx}")
                        else:
                            target = loop_dir / f"{fx_key}_{loop_idx}.pdf"
                        res, dt_ms = session.call_tool(
                            "score_export",
                            {
                                "document": doc,
                                "format": fmt,
                                "path": str(target),
                                "options": {"first_page": 0, "last_page": -1},
                            },
                        )
                        art_key = f"w3.{fx_key}.{fmt}"
                        art_info = _verify_export_artifacts(res, art_key, expected_path=target, is_dir=is_dir)
                        _record_export_artifact(export_artifacts, art_key, art_info)
                        w3_fmt_totals[fmt] += dt_ms
                        w3_fx_totals[fx_key][fmt] += dt_ms
            w3_render_ms = sum(w3_fmt_totals.values())
            for _, doc in w3_docs:
                _, dt_close = session.call_tool("score_close", {"document": doc})
                w3_close_ms += dt_close
            shutil.rmtree(scratch / "w3", ignore_errors=True)
            w3_total_ms = w3_open_ms + w3_render_ms + w3_close_ms

            metrics["w3.total_ms"] = w3_total_ms
            metrics["w3.render_total_ms"] = w3_render_ms
            metrics["w3.per_loop_ms"] = w3_render_ms / w3_loops
            for fmt, val in w3_fmt_totals.items():
                metrics[f"w3.format.{fmt}_ms"] = val / w3_loops
            for fx_key, by_fmt in w3_fx_totals.items():
                for fmt, val in by_fmt.items():
                    metrics[f"w3.fixture.{fx_key}.{fmt}_ms"] = val / w3_loops

            # ------------------------------------------------------------------
            # W4_export_roundtrip: evening, N loops of mscz/musicxml/mxl/midi
            # ------------------------------------------------------------------
            w4_loops = int(counts["w4_loops"])
            w4_formats = [
                ("mscz", "mscz"),
                ("musicxml", "musicxml"),
                ("mxl", "mxl"),
                ("midi", "mid"),
            ]
            w4_fmt_totals: dict[str, dict[str, float]] = {
                fmt: {"export": 0.0, "reopen": 0.0, "close": 0.0, "total": 0.0} for fmt, _ in w4_formats
            }
            w4_open, w4_open_ms = session.call_tool("score_open", {"path": str(fixtures["evening.musicxml"])})
            w4_doc = w4_open["document"]
            for loop_idx in range(w4_loops):
                loop_dir = _reset_dir(scratch / "w4")
                for fmt, ext in w4_formats:
                    out_file = loop_dir / f"roundtrip_{loop_idx}.{ext}"
                    res, t_exp = session.call_tool(
                        "score_export",
                        {"document": w4_doc, "format": fmt, "path": str(out_file)},
                    )
                    art_key = f"w4.{fmt}"
                    art_info = _verify_export_artifacts(res, art_key, expected_path=out_file, is_dir=False)
                    _record_export_artifact(export_artifacts, art_key, art_info)
                    reopened, t_reopen = session.call_tool("score_open", {"path": str(out_file)})
                    _, t_close = session.call_tool("score_close", {"document": reopened["document"]})

                    ft = w4_fmt_totals[fmt]
                    ft["export"] += t_exp
                    ft["reopen"] += t_reopen
                    ft["close"] += t_close
                    ft["total"] += t_exp + t_reopen + t_close
            w4_loops_ms = sum(ft["total"] for ft in w4_fmt_totals.values())
            _, w4_close_ms = session.call_tool("score_close", {"document": w4_doc})
            shutil.rmtree(scratch / "w4", ignore_errors=True)
            w4_total_ms = w4_open_ms + w4_loops_ms + w4_close_ms

            metrics["w4.total_ms"] = w4_total_ms
            metrics["w4.loops_total_ms"] = w4_loops_ms
            metrics["w4.per_loop_ms"] = w4_loops_ms / w4_loops
            for fmt, ft in w4_fmt_totals.items():
                metrics[f"w4.format.{fmt}.total_ms"] = ft["total"] / w4_loops
                metrics[f"w4.format.{fmt}.export_ms"] = ft["export"] / w4_loops
                metrics[f"w4.format.{fmt}.reopen_ms"] = ft["reopen"] / w4_loops
                metrics[f"w4.format.{fmt}.close_ms"] = ft["close"] / w4_loops

            # ------------------------------------------------------------------
            # W5_audio_synthesis: evening + hairpins_and_repeats, wav/flac/opus
            # ------------------------------------------------------------------
            w5_loops = int(counts["w5_loops"])
            w5_fixtures = [
                ("evening_musicxml", fixtures["evening.musicxml"]),
                ("hairpins_and_repeats_mscx", fixtures["hairpins_and_repeats.mscx"]),
            ]
            # tools.json score_export enum supports wav/flac/opus/mp3 (Opus uses Ogg container).
            w5_formats = [("wav", "wav"), ("flac", "flac"), ("opus", "opus")]
            w5_fmt_totals = {"wav": 0.0, "flac": 0.0, "opus": 0.0}
            w5_fx_totals: dict[str, dict[str, float]] = {
                fx_key: {"wav": 0.0, "flac": 0.0, "opus": 0.0} for fx_key, _ in w5_fixtures
            }
            w5_open_ms = 0.0
            w5_close_ms = 0.0
            w5_docs: list[tuple[str, str]] = []
            for fx_key, fx_path in w5_fixtures:
                opened, dt_open = session.call_tool("score_open", {"path": str(fx_path)})
                w5_open_ms += dt_open
                w5_docs.append((fx_key, opened["document"]))

            for loop_idx in range(w5_loops):
                loop_dir = _reset_dir(scratch / "w5")
                for fx_key, doc in w5_docs:
                    for fmt, ext in w5_formats:
                        out_file = loop_dir / f"{fx_key}_{loop_idx}.{ext}"
                        res, dt_ms = session.call_tool(
                            "score_export",
                            {"document": doc, "format": fmt, "path": str(out_file)},
                        )
                        art_key = f"w5.{fx_key}.{fmt}"
                        art_info = _verify_export_artifacts(res, art_key, expected_path=out_file, is_dir=False)
                        _record_export_artifact(export_artifacts, art_key, art_info)
                        w5_fmt_totals[fmt] += dt_ms
                        w5_fx_totals[fx_key][fmt] += dt_ms
            w5_synth_ms = sum(w5_fmt_totals.values())
            for _, doc in w5_docs:
                _, dt_close = session.call_tool("score_close", {"document": doc})
                w5_close_ms += dt_close
            shutil.rmtree(scratch / "w5", ignore_errors=True)
            w5_total_ms = w5_open_ms + w5_synth_ms + w5_close_ms

            metrics["w5.total_ms"] = w5_total_ms
            metrics["w5.synth_total_ms"] = w5_synth_ms
            metrics["w5.per_loop_ms"] = w5_synth_ms / w5_loops
            for fmt, val in w5_fmt_totals.items():
                metrics[f"w5.format.{fmt}_ms"] = val / w5_loops
            for fx_key, by_fmt in w5_fx_totals.items():
                for fmt, val in by_fmt.items():
                    metrics[f"w5.fixture.{fx_key}.{fmt}_ms"] = val / w5_loops

            # ------------------------------------------------------------------
            # W6_memory_trajectory: N iterations open -> edit -> SVG -> close
            # ------------------------------------------------------------------
            w6_iters = int(counts["w6_iters"])
            w6_checkpoints = set(counts["w6_sample_iters"])
            memory_trajectory["before_w6"] = session.sample_memory()

            w6_total_ms = 0.0
            for it in range(1, w6_iters + 1):
                svg_dir = _reset_dir(scratch / "w6_svg")
                opened, t_open = session.call_tool("score_open", {"path": str(fixtures["evening.musicxml"])})
                doc = opened["document"]
                _, t_phrase = session.call_tool(
                    "score_write_phrase",
                    {
                        "document": doc,
                        "lanes": [{"measure": 1, "staff": 1, "voice": 1, "content": "D5:q F5:e G5:e A5:h"}],
                    },
                )
                svg_res, t_svg = session.call_tool(
                    "score_export",
                    {
                        "document": doc,
                        "format": "svg",
                        "path": str(svg_dir),
                        "options": {"first_page": 0, "last_page": -1},
                    },
                )
                w6_art_info = _verify_export_artifacts(svg_res, f"w6.iter_{it}.svg", expected_path=svg_dir, is_dir=True)
                _record_export_artifact(export_artifacts, "w6.evening_musicxml.svg", w6_art_info)
                _, t_close = session.call_tool("score_close", {"document": doc})
                w6_total_ms += t_open + t_phrase + t_svg + t_close
                if it in w6_checkpoints:
                    memory_trajectory[f"iter_{it}"] = session.sample_memory()
            shutil.rmtree(scratch / "w6_svg", ignore_errors=True)

            steady_wall_ms = (time.perf_counter_ns() - steady_t0) / 1e6
            metrics["w6.total_ms"] = w6_total_ms
            metrics["w6.per_iter_ms"] = w6_total_ms / w6_iters
            metrics["session.steady_state_rpc_ms"] = (
                w1_total_ms + w2_total_ms + w3_total_ms + w4_total_ms + w5_total_ms + w6_total_ms
            )
            metrics["session.steady_state_wall_ms"] = steady_wall_ms

            exit_stats = session.close()
            total_wall_ms = (time.perf_counter_ns() - session.spawn_ns) / 1e6
            metrics["session.wall_ms"] = total_wall_ms

            if exit_stats.get("pre_exit_memory"):
                memory_trajectory["pre_exit"] = exit_stats["pre_exit_memory"]

            # Expose CPU and memory trajectory points as first-class statistical metrics.
            for cpu_key in ("user_cpu_ms", "kernel_cpu_ms", "total_cpu_ms"):
                if cpu_key in exit_stats and exit_stats[cpu_key] is not None:
                    metrics[f"session.{cpu_key}"] = float(exit_stats[cpu_key])
            peak_rss_candidates = [
                val
                for val in (
                    exit_stats.get("peak_rss_bytes"),
                    exit_stats.get("max_rss_bytes"),
                    *(snap.get("peak_rss_bytes") for snap in memory_trajectory.values()),
                    *(snap.get("vm_hwm_bytes") for snap in memory_trajectory.values()),
                    *(snap.get("rss_bytes") for snap in memory_trajectory.values()),
                )
                if val is not None
            ]
            if peak_rss_candidates:
                metrics["mem.peak_rss_bytes"] = float(max(peak_rss_candidates))
            for extra_key in ("page_fault_count", "peak_pagefile_usage_bytes", "minflt", "majflt", "max_rss_bytes"):
                if extra_key in exit_stats and exit_stats[extra_key] is not None:
                    metrics[f"session.{extra_key}"] = float(exit_stats[extra_key])

            for stage, snap in memory_trajectory.items():
                for field in ("rss_bytes", "private_bytes", "pss_bytes", "private_dirty_bytes"):
                    val = snap.get(field)
                    if val is not None:
                        metrics[f"mem.{stage}.{field}"] = float(val)

            last_iter_key = f"iter_{max(counts['w6_sample_iters'])}"
            if "iter_1" in memory_trajectory and last_iter_key in memory_trajectory:
                first_snap = memory_trajectory["iter_1"]
                last_snap = memory_trajectory[last_iter_key]
                for field in ("rss_bytes", "private_bytes", "pss_bytes", "private_dirty_bytes"):
                    v1 = first_snap.get(field)
                    v_last = last_snap.get(field)
                    if v1 is not None and v_last is not None:
                        metrics[f"mem.w6.growth_iter1_to_last.{field}"] = float(v_last - v1)

            return {
                "metrics": metrics,
                "memory_trajectory": memory_trajectory,
                "export_artifacts": export_artifacts,
                "exit_stats": {k: v for k, v in exit_stats.items() if k != "pre_exit_memory"},
                "tool_calls_total": session.total_tool_calls,
                "tool_calls_ok": session.ok_tool_calls,
            }
        except Exception:
            session.abort()
            raise


# ---------------------------------------------------------------------------
# Statistical analysis (median, p95, mean, IQR, paired delta, bootstrap CI)
# ---------------------------------------------------------------------------


def _quantile(sorted_vals: list[float], q: float) -> float:
    n = len(sorted_vals)
    if n == 0:
        raise ValueError("Cannot compute quantile of empty sequence")
    if n == 1:
        return sorted_vals[0]
    pos = q * (n - 1)
    lo = math.floor(pos)
    hi = math.ceil(pos)
    if lo == hi:
        return sorted_vals[lo]
    frac = pos - lo
    return sorted_vals[lo] + frac * (sorted_vals[hi] - sorted_vals[lo])


def _summarize_samples(samples: list[float]) -> dict[str, Any]:
    ordered = sorted(samples)
    p25 = _quantile(ordered, 0.25)
    p50 = _quantile(ordered, 0.50)
    p75 = _quantile(ordered, 0.75)
    p95 = _quantile(ordered, 0.95)
    return {
        "n": len(samples),
        "samples": samples,
        "median": p50,
        "p95": p95,
        "mean": statistics.fmean(samples),
        "stdev": statistics.stdev(samples) if len(samples) >= 2 else 0.0,
        "min": ordered[0],
        "max": ordered[-1],
        "iqr": p75 - p25,
    }


def _exact_sign_test_p(neg_count: int, pos_count: int) -> float:
    """Exact two-sided binomial sign test p-value (dropping zero ties)."""
    n = neg_count + pos_count
    if n == 0:
        return 1.0
    k = min(neg_count, pos_count)
    tail = sum(math.comb(n, i) for i in range(k + 1))
    return min(1.0, (2.0 * tail) / float(1 << n))


def _bootstrap_paired_delta_ci95(
    a_samples: list[float],
    b_samples: list[float],
    resamples: int = BOOTSTRAP_RESAMPLES,
    seed: int = BOOTSTRAP_SEED,
) -> list[float] | None:
    pairs = [(a, b) for a, b in zip(a_samples, b_samples) if a > 0.0]
    if not pairs:
        return None
    if len(pairs) == 1:
        a0, b0 = pairs[0]
        delta = (b0 - a0) / a0 * 100.0
        return [delta, delta]
    deltas = [(b - a) / a * 100.0 for a, b in pairs]
    rng = random.Random(seed)
    n = len(deltas)
    boot_medians: list[float] = []
    for _ in range(resamples):
        drawn = [deltas[rng.randrange(n)] for _ in range(n)]
        drawn.sort()
        boot_medians.append(_quantile(drawn, 0.50))
    boot_medians.sort()
    return [_quantile(boot_medians, 0.025), _quantile(boot_medians, 0.975)]


def compute_paired_stats(
    rounds_a: list[dict[str, float]],
    rounds_b: list[dict[str, float]],
) -> dict[str, Any]:
    common_keys = sorted(set(rounds_a[0]).intersection(*rounds_a[1:], *rounds_b))
    stats: dict[str, Any] = {}
    for idx, key in enumerate(common_keys):
        a_vals = [r[key] for r in rounds_a]
        b_vals = [r[key] for r in rounds_b]
        a_sum = _summarize_samples(a_vals)
        b_sum = _summarize_samples(b_vals)

        abs_deltas = [b - a for a, b in zip(a_vals, b_vals)]
        ordered_abs = sorted(abs_deltas)
        neg_count = sum(1 for d in abs_deltas if d < 0.0)
        pos_count = sum(1 for d in abs_deltas if d > 0.0)
        zero_count = len(abs_deltas) - neg_count - pos_count
        sign_p = _exact_sign_test_p(neg_count, pos_count)

        # Signed growth metrics can cross zero or be negative; percentage deltas are
        # meaningless/inverted on them, so report only absolute deltas and sign stats.
        is_signed_metric = key.startswith("mem.w6.growth_")
        if is_signed_metric:
            paired_deltas: list[float | None] = [None for _ in a_vals]
            valid_deltas: list[float] = []
            ratio_of_medians_delta: float | None = None
            ci95: list[float] | None = None
        else:
            paired_deltas = [((b - a) / a * 100.0) if a > 0.0 else None for a, b in zip(a_vals, b_vals)]
            valid_deltas = [d for d in paired_deltas if d is not None]
            ratio_of_medians_delta = (
                ((b_sum["median"] - a_sum["median"]) / a_sum["median"] * 100.0) if a_sum["median"] > 0.0 else None
            )
            ci95 = _bootstrap_paired_delta_ci95(a_vals, b_vals, seed=BOOTSTRAP_SEED + idx)

        if valid_deltas:
            ordered_deltas = sorted(valid_deltas)
            median_delta: float | None = _quantile(ordered_deltas, 0.50)
            mean_delta: float | None = statistics.fmean(valid_deltas)
            delta_range_pct: list[float] | None = [ordered_deltas[0], ordered_deltas[-1]]
        else:
            median_delta = None
            mean_delta = None
            delta_range_pct = None

        stats[key] = {
            "a": a_sum,
            "b": b_sum,
            "paired_deltas_pct": paired_deltas,
            "median_paired_delta_pct": median_delta,
            "mean_paired_delta_pct": mean_delta,
            "paired_delta_range_pct": delta_range_pct,
            "ratio_of_medians_delta_pct": ratio_of_medians_delta,
            "paired_abs_delta": {
                "median": _quantile(ordered_abs, 0.50),
                "min": ordered_abs[0],
                "max": ordered_abs[-1],
            },
            "same_sign_count": {
                "negative": neg_count,
                "positive": pos_count,
                "zero": zero_count,
            },
            "sign_test_p": sign_p,
            "bootstrap_ci95_paired_delta_pct": ci95,
        }
    return stats


# ---------------------------------------------------------------------------
# CLI & main driver
# ---------------------------------------------------------------------------


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary-a", type=Path, required=True, help="Path to arm A engrave-mcp binary")
    parser.add_argument("--label-a", type=str, default="baseline", help="Human label for arm A (default: baseline)")
    parser.add_argument("--commit-a", type=str, default=None, help="Optional git commit provenance for arm A binary")
    parser.add_argument("--binary-b", type=Path, required=True, help="Path to arm B engrave-mcp binary")
    parser.add_argument("--label-b", type=str, default="current", help="Human label for arm B (default: current)")
    parser.add_argument("--commit-b", type=str, default=None, help="Optional git commit provenance for arm B binary")
    parser.add_argument(
        "--assets",
        type=Path,
        default=REPO_ROOT / ".runtime/assets",
        help="Path to runtime assets directory passed via --resources",
    )
    parser.add_argument(
        "--soundfont",
        type=Path,
        default=REPO_ROOT / ".runtime/soundfonts/FluidR3Mono_GM.sf3",
        help="Path to SoundFont (.sf2/.sf3) passed via --soundfont",
    )
    parser.add_argument(
        "--inputs-dir",
        type=Path,
        default=REPO_ROOT / "vendor/engrave/tests/data/inputs",
        help="Path to benchmark score fixtures directory",
    )
    parser.add_argument("--rounds", type=int, default=6, help="Number of paired AB/BA rounds (default: 6)")
    parser.add_argument(
        "--burn-in",
        type=int,
        default=None,
        help="Number of discarded untimed AB burn-in pairs before timed rounds (default: 1, or 0 with --quick)",
    )
    parser.add_argument("--out", type=Path, required=True, help="Output JSON report path")
    parser.add_argument(
        "--pin-cpus",
        type=str,
        default=None,
        help="Optional Linux CPU list (e.g. '0,1,2,3' or '0-3') for child process affinity",
    )
    parser.add_argument("--quick", action="store_true", help="Reduced workload loop counts for fast verification")
    args = parser.parse_args(argv)
    if args.rounds < 1:
        parser.error("--rounds must be >= 1")
    if args.burn_in is None:
        args.burn_in = 0 if args.quick else 1
    if args.burn_in < 0:
        parser.error("--burn-in must be >= 0")
    if args.pin_cpus is not None and (sys.platform == "win32" or not hasattr(os, "sched_setaffinity")):
        parser.error("--pin-cpus is only supported on Linux (os.sched_setaffinity)")
    return args


def _format_summary_table(stats: dict[str, Any], label_a: str, label_b: str) -> str:
    headline_keys = [
        ("w0.total_ms", "ms"),
        ("w1.total_ms", "ms"),
        ("w2.total_ms", "ms"),
        ("w3.total_ms", "ms"),
        ("w3.format.svg_ms", "ms"),
        ("w3.format.png_ms", "ms"),
        ("w3.format.pdf_ms", "ms"),
        ("w4.total_ms", "ms"),
        ("w5.total_ms", "ms"),
        ("w5.format.wav_ms", "ms"),
        ("w5.format.flac_ms", "ms"),
        ("w5.format.opus_ms", "ms"),
        ("w6.total_ms", "ms"),
        ("session.steady_state_rpc_ms", "ms"),
        ("session.steady_state_wall_ms", "ms"),
        ("session.total_cpu_ms", "ms"),
        ("mem.startup.rss_bytes", "MiB"),
        ("mem.warmup.rss_bytes", "MiB"),
        ("mem.peak_rss_bytes", "MiB"),
    ]
    lines = [
        f"{'Metric':<34} {label_a + ' p50':>13} {label_b + ' p50':>13} {'Delta%':>9} {'Range%':>19} {'Sign (p)':>14}",
        "-" * 107,
    ]
    for key, unit in headline_keys:
        if key not in stats:
            continue
        entry = stats[key]
        scale = 1.0 / (1024.0 * 1024.0) if unit == "MiB" else 1.0
        a_val = entry["a"]["median"] * scale
        b_val = entry["b"]["median"] * scale
        delta = entry["median_paired_delta_pct"]
        rng = entry["paired_delta_range_pct"]
        ssc = entry["same_sign_count"]
        p_val = entry["sign_test_p"]
        delta_s = f"{delta:+.2f}%" if delta is not None else "n/a"
        rng_s = f"[{rng[0]:+.2f}%, {rng[1]:+.2f}%]" if rng is not None else "n/a"
        sign_s = f"{ssc['negative']}-/{ssc['positive']}+ ({p_val:.3f})"
        lines.append(
            f"{key:<34} {a_val:>10.2f} {unit:<2} {b_val:>10.2f} {unit:<2} {delta_s:>9} {rng_s:>19} {sign_s:>14}"
        )
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    binary_a = args.binary_a.resolve()
    binary_b = args.binary_b.resolve()
    assets = args.assets.resolve()
    soundfont = args.soundfont.resolve()
    inputs_dir = args.inputs_dir.resolve()
    out_path = args.out.resolve()

    for label, path, expect_dir in (
        ("--binary-a", binary_a, False),
        ("--binary-b", binary_b, False),
        ("--assets", assets, True),
        ("--soundfont", soundfont, False),
        ("--inputs-dir", inputs_dir, True),
    ):
        ok = path.is_dir() if expect_dir else path.is_file()
        if not ok:
            raise FileNotFoundError(f"{label} does not exist: {path}")

    # The golden readers import their codecs lazily. Load them before measuring either arm.
    for module in ("pymupdf", "PIL.Image", "numpy"):
        importlib.import_module(module)
    pin_cpus = parse_cpu_list(args.pin_cpus) if args.pin_cpus is not None else None
    fixtures = resolve_fixtures(inputs_dir)
    counts = loop_counts_for_mode(args.quick)

    order_schedule = [("a", "b") if (r % 2 == 0) else ("b", "a") for r in range(args.rounds)]
    binary_a_meta = _binary_metadata(binary_a, args.label_a, args.commit_a)
    binary_b_meta = _binary_metadata(binary_b, args.label_b, args.commit_b)

    metadata: dict[str, Any] = {
        "schema_version": 1,
        "timestamp_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "host": {
            "platform": sys.platform,
            "platform_detail": platform.platform(),
            "system": platform.system(),
            "release": platform.release(),
            "version": platform.version(),
            "machine": platform.machine(),
            "python_version": platform.python_version(),
            "cpu_model": _cpu_model_name(),
            "logical_cores": os.cpu_count(),
            "ram_total_bytes": _total_ram_bytes(),
            "pinned_cpus": pin_cpus,
        },
        "memory_semantics": {
            "active_platform": "windows" if sys.platform == "win32" else "linux",
            "linux": {
                "private_bytes": "RssAnon (/proc/<pid>/status; fallback Private_Dirty)",
                "rss_bytes": "VmRSS (/proc/<pid>/status)",
                "peak_rss_bytes": "max(ru_maxrss, sampled VmHWM, sampled VmRSS)",
            },
            "windows": {
                "private_bytes": "PrivateUsage(commit) (PROCESS_MEMORY_COUNTERS_EX)",
                "rss_bytes": "WorkingSetSize (PROCESS_MEMORY_COUNTERS_EX)",
                "peak_rss_bytes": "max(PeakWorkingSetSize, sampled WorkingSetSize)",
            },
        },
        "git": {
            "host_repo": _git_info(REPO_ROOT),
            "vendor_engrave": _git_info(REPO_ROOT / "vendor/engrave"),
        },
        "binary_a": binary_a_meta,
        "binary_b": binary_b_meta,
        "binaries": {
            "a": binary_a_meta,
            "b": binary_b_meta,
        },
        "burn_in_rounds": args.burn_in,
        "config": {
            "rounds": args.rounds,
            "burn_in_rounds": args.burn_in,
            "quick": args.quick,
            "order_schedule": [list(pair) for pair in order_schedule],
            "bootstrap_resamples": BOOTSTRAP_RESAMPLES,
            "bootstrap_seed": BOOTSTRAP_SEED,
            "dispersion_note": (
                "At small n, paired_delta_range_pct and exact two-sided sign_test_p are the primary "
                "dispersion/significance summaries; bootstrap_ci95_paired_delta_pct is retained for "
                "backwards compatibility."
            ),
            "assets": str(assets),
            "soundfont": str(soundfont),
            "soundfont_size_bytes": soundfont.stat().st_size,
            "inputs_dir": str(inputs_dir),
            "loop_counts": counts,
            "audio_formats": ["wav", "flac", "opus"],
            "fixtures": {
                name: {"path": str(path), "size_bytes": path.stat().st_size} for name, path in fixtures.items()
            },
        },
    }

    arms_cfg = {
        "a": (binary_a, args.label_a),
        "b": (binary_b, args.label_b),
    }

    bench_t0 = time.perf_counter()

    # Optional untimed burn-in AB pairs to warm OS page cache, CPU turbo, and FS metadata.
    for burn_idx in range(args.burn_in):
        burn_arms: dict[str, dict[str, Any]] = {}
        for arm_id in ("a", "b"):
            bin_path, arm_label = arms_cfg[arm_id]
            result = run_arm_session(
                binary=bin_path,
                assets=assets,
                soundfont=soundfont,
                fixtures=fixtures,
                counts=counts,
                pin_cpus=pin_cpus,
            )
            burn_arms[arm_id] = result
            m = result["metrics"]
            steady_ms = m["session.steady_state_rpc_ms"]
            startup_ms = m["w0.total_ms"]
            peak_mib = m.get("mem.peak_rss_bytes", 0.0) / (1024.0 * 1024.0)
            print(
                f"[burn-in {burn_idx + 1}/{args.burn_in}] {arm_id.upper()} ({arm_label}): "
                f"startup={startup_ms:.1f}ms steady_rpc={steady_ms:.1f}ms "
                f"peak_rss={peak_mib:.1f}MiB calls={result['tool_calls_ok']}/{result['tool_calls_total']} ok "
                f"(discarded)",
                flush=True,
            )
        _assert_round_artifact_parity(burn_arms["a"], burn_arms["b"], f"burn-in {burn_idx + 1}")

    raw_rounds: list[dict[str, Any]] = []
    metrics_a_by_round: list[dict[str, float]] = []
    metrics_b_by_round: list[dict[str, float]] = []
    total_calls = 0
    total_ok_calls = 0

    for round_idx, order in enumerate(order_schedule):
        round_record: dict[str, Any] = {
            "round": round_idx + 1,
            "order": list(order),
            "arms": {},
        }
        for arm_id in order:
            bin_path, arm_label = arms_cfg[arm_id]
            result = run_arm_session(
                binary=bin_path,
                assets=assets,
                soundfont=soundfont,
                fixtures=fixtures,
                counts=counts,
                pin_cpus=pin_cpus,
            )
            round_record["arms"][arm_id] = result
            total_calls += result["tool_calls_total"]
            total_ok_calls += result["tool_calls_ok"]

            m = result["metrics"]
            steady_ms = m["session.steady_state_rpc_ms"]
            startup_ms = m["w0.total_ms"]
            peak_mib = m.get("mem.peak_rss_bytes", 0.0) / (1024.0 * 1024.0)
            print(
                f"[round {round_idx + 1}/{args.rounds}] {arm_id.upper()} ({arm_label}): "
                f"startup={startup_ms:.1f}ms steady_rpc={steady_ms:.1f}ms "
                f"peak_rss={peak_mib:.1f}MiB calls={result['tool_calls_ok']}/{result['tool_calls_total']} ok",
                flush=True,
            )

        _assert_round_artifact_parity(
            round_record["arms"]["a"],
            round_record["arms"]["b"],
            f"round {round_idx + 1}",
        )
        metrics_a_by_round.append(round_record["arms"]["a"]["metrics"])
        metrics_b_by_round.append(round_record["arms"]["b"]["metrics"])
        raw_rounds.append(round_record)

    stats = compute_paired_stats(metrics_a_by_round, metrics_b_by_round)
    elapsed_total_s = time.perf_counter() - bench_t0

    report = {
        "metadata": metadata,
        "summary": {
            "elapsed_seconds": elapsed_total_s,
            "total_tool_calls": total_calls,
            "ok_tool_calls": total_ok_calls,
            "all_ok": total_calls > 0 and total_calls == total_ok_calls,
        },
        "stats": stats,
        "rounds": raw_rounds,
    }

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(report, indent=2, sort_keys=False) + "\n", encoding="utf-8", newline="\n")

    print()
    print(_format_summary_table(stats, args.label_a, args.label_b))
    print(f"\nWrote {out_path} ({total_ok_calls}/{total_calls} tool calls ok in {elapsed_total_s:.1f}s)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
