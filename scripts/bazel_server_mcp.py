#!/usr/bin/env python3
"""Minimal stdio MCP server that keeps Bazel server JVMs warm across agent commands.

On Windows, agent shell runners typically execute each command inside a Job Object
with KILL_ON_JOB_CLOSE, which terminates any Bazel JVM spawned inside that command.
Running this lightweight MCP server inside the IDE/agent host keeps the Bazel JVM
alive outside per-command Job Objects so subsequent `bazel` / `bbuild.py` / `gate.py`
invocations reuse the warm server automatically.

Zero third-party dependencies (Python 3.10+ stdlib only).
"""

from __future__ import annotations

import argparse
import ctypes
import json
import os
import subprocess
import sys
import threading
from collections.abc import Sequence
from pathlib import Path
from typing import Any

_SCRIPTS_DIR = str(Path(__file__).resolve().parent)
if _SCRIPTS_DIR not in sys.path:
    sys.path.insert(0, _SCRIPTS_DIR)

from _bazel_common import find_bazel as _find_bazel  # noqa: E402
from _bazel_common import sanitize_bazel_env  # noqa: E402

PROTOCOL_VERSION = "2024-11-05"
SERVER_INFO = {"name": "bazel-server-mcp", "version": "0.1.0"}


def default_projects(repo_root: Path) -> dict[str, Path]:
    projects: dict[str, Path] = {}
    if (repo_root / "vendor/engrave/MODULE.bazel").is_file():
        projects["host"] = repo_root
        projects["engine"] = (repo_root / "vendor/engrave").resolve()
    else:
        projects["engine"] = repo_root
    return projects


def load_projects(
    repo_root: Path,
    config_path: Path | None,
    cli_projects: list[str],
) -> dict[str, Path]:
    projects = default_projects(repo_root)
    if config_path is not None:
        raw = json.loads(config_path.read_text(encoding="utf-8"))
        mapping = raw.get("projects", raw) if isinstance(raw, dict) else {}
        for name, value in mapping.items():
            projects[str(name)] = Path(value).expanduser().resolve()
    for spec in cli_projects:
        if "=" not in spec:
            raise ValueError(f"Expected --project NAME=PATH, got: {spec!r}")
        name, raw_path = spec.split("=", 1)
        name = name.strip()
        if not name:
            raise ValueError(f"Empty project name in --project {spec!r}")
        projects[name] = Path(raw_path).expanduser().resolve()
    return projects


def find_bazel(workspace: Path) -> str:
    try:
        return _find_bazel(workspace)
    except FileNotFoundError as exc:
        raise RuntimeError(str(exc)) from exc


def pid_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    if os.name == "nt":
        process_query_limited_information = 0x1000
        still_active = 259
        kernel32 = ctypes.windll.kernel32
        handle = kernel32.OpenProcess(process_query_limited_information, False, pid)
        if not handle:
            return False
        try:
            exit_code = ctypes.c_ulong(0)
            if not kernel32.GetExitCodeProcess(handle, ctypes.byref(exit_code)):
                return False
            return exit_code.value == still_active
        finally:
            kernel32.CloseHandle(handle)
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def read_pid_from_output_base(output_base: Path) -> int | None:
    pid_file = output_base / "server/server.pid.txt"
    if not pid_file.is_file():
        return None
    try:
        pid = int(pid_file.read_text(encoding="utf-8").strip())
    except (OSError, ValueError):
        return None
    return pid if pid_alive(pid) else None


class BazelServerManager:
    def __init__(
        self,
        projects: dict[str, Path],
        default_project: str | None = None,
        *,
        repo_root: Path | None = None,
    ) -> None:
        if not projects:
            raise ValueError("At least one Bazel project must be configured")
        self.projects = dict(projects)
        self.default_project = default_project or next(iter(self.projects))
        if self.default_project not in self.projects:
            raise ValueError(f"Unknown default project {self.default_project!r}")
        self._repo_root = (repo_root or Path(__file__).resolve().parents[1]).resolve()
        self._output_bases: dict[str, Path] = {}
        self._preloaded_pids: dict[str, int] = {}
        self._lock = threading.Lock()

    def _resolve_project(self, name: str | None) -> tuple[str, Path]:
        selected = name or self.default_project
        if selected not in self.projects:
            known = ", ".join(sorted(self.projects))
            raise ValueError(f"Unknown project {selected!r}; configured projects: {known}")
        workspace = self.projects[selected]
        if not workspace.is_dir():
            raise RuntimeError(f"Workspace directory does not exist: {workspace}")
        return selected, workspace

    def start(self, project: str | None = None) -> dict[str, Any]:
        name, workspace = self._resolve_project(project)
        bazel = find_bazel(workspace)
        # Use Bazel's default startup options so subsequent `bbuild.py` / `gate.py` / `bazel`
        # invocations match startup flags identically and reuse this JVM without restarting it.
        with self._lock:
            proc = subprocess.run(
                [bazel, "info", "server_pid", "output_base"],
                cwd=workspace,
                env=sanitize_bazel_env(),
                capture_output=True,
                text=True,
            )
            if proc.returncode != 0:
                raise RuntimeError(proc.stderr.strip() or f"bazel info failed with exit {proc.returncode}")
            values: dict[str, str] = {}
            for line in proc.stdout.splitlines():
                if ": " in line:
                    key, val = line.split(": ", 1)
                    values[key.strip()] = val.strip()
            pid = int(values["server_pid"])
            output_base = Path(values["output_base"])
            self._output_bases[name] = output_base
            return {
                "project": name,
                "workspace": str(workspace),
                "server_pid": pid,
                "output_base": str(output_base),
                "running": pid_alive(pid),
            }

    def ensure_warm(self, project: str) -> dict[str, Any] | None:
        with self._lock:
            output_base = self._output_bases.get(project)
        if output_base is not None and read_pid_from_output_base(output_base) is not None:
            return None
        return self.start(project)

    def ensure_preloaded(
        self,
        project: str,
        targets: Sequence[str] = (),
        *,
        server_pid: int | None = None,
    ) -> int | None:
        name, workspace = self._resolve_project(project)
        if name != "host":
            return None
        pid = server_pid
        if pid is None:
            with self._lock:
                output_base = self._output_bases.get(name)
            pid = read_pid_from_output_base(output_base) if output_base is not None else None
        if pid is None:
            pid = int(self.start(name)["server_pid"])
        with self._lock:
            if self._preloaded_pids.get(name) == pid:
                return None

        # Run without holding self._lock so MCP tool calls (e.g. status) never block on preload.
        cmd = [
            sys.executable,
            str(self._repo_root / "scripts/bbuild.py"),
            "--profile",
            "release",
            "preload",
            *targets,
        ]
        proc = subprocess.run(
            cmd,
            cwd=workspace,
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
        )
        if proc.returncode != 0:
            detail = (proc.stderr or proc.stdout).strip()
            raise RuntimeError(detail or f"bbuild.py preload failed with exit {proc.returncode}")

        with self._lock:
            output_base = self._output_bases.get(name)
        live_pid = read_pid_from_output_base(output_base) if output_base is not None else None
        recorded_pid = live_pid if live_pid is not None else pid
        with self._lock:
            self._preloaded_pids[name] = recorded_pid
        return recorded_pid

    def status(self) -> dict[str, Any]:
        with self._lock:
            output_bases = dict(self._output_bases)
            preloaded_pids = dict(self._preloaded_pids)
        items: list[dict[str, Any]] = []
        for name, workspace in self.projects.items():
            output_base = output_bases.get(name)
            pid = read_pid_from_output_base(output_base) if output_base is not None else None
            entry: dict[str, Any] = {
                "project": name,
                "workspace": str(workspace),
                "default": name == self.default_project,
                "known_output_base": str(output_base) if output_base is not None else None,
                "server_pid": pid,
                "running": pid is not None if output_base is not None else None,
                "preloaded": pid is not None and preloaded_pids.get(name) == pid,
            }
            items.append(entry)
        return {"projects": items}


def start_keepalive_thread(
    manager: BazelServerManager,
    warm_projects: list[str],
    interval_secs: float,
    stop_event: threading.Event,
    *,
    preload: bool = False,
    preload_targets: Sequence[str] = (),
) -> threading.Thread | None:
    if not warm_projects:
        return None

    def loop() -> None:
        while not stop_event.is_set():
            for name in warm_projects:
                if stop_event.is_set():
                    return
                info: dict[str, Any] | None = None
                try:
                    info = manager.ensure_warm(name)
                    if info is not None:
                        sys.stderr.write(f"bazel-server-mcp: warmed {name} (pid={info['server_pid']})\n")
                        sys.stderr.flush()
                except Exception as exc:
                    sys.stderr.write(f"bazel-server-mcp: failed to warm {name}: {exc}\n")
                    sys.stderr.flush()
                    continue
                if preload and name == "host" and not stop_event.is_set():
                    try:
                        preloaded_pid = manager.ensure_preloaded(
                            name,
                            preload_targets,
                            server_pid=info["server_pid"] if info is not None else None,
                        )
                        if preloaded_pid is not None:
                            sys.stderr.write(f"bazel-server-mcp: preloaded {name} (pid={preloaded_pid})\n")
                            sys.stderr.flush()
                    except Exception as exc:
                        sys.stderr.write(f"bazel-server-mcp: failed to preload {name}: {exc}\n")
                        sys.stderr.flush()
            if interval_secs <= 0:
                return
            stop_event.wait(interval_secs)

    thread = threading.Thread(target=loop, name="bazel-keepalive", daemon=True)
    thread.start()
    return thread


def tool_definitions(manager: BazelServerManager) -> list[dict[str, Any]]:
    names = list(manager.projects)
    return [
        {
            "name": "bazel_server_start",
            "description": (
                "Start (or confirm) a persistent Bazel JVM server for a configured project so "
                "subsequent shell build commands reuse it without JVM startup overhead."
            ),
            "inputSchema": {
                "type": "object",
                "properties": {
                    "project": {
                        "type": "string",
                        "enum": names,
                        "description": f"Project key (default: {manager.default_project}).",
                    }
                },
                "additionalProperties": False,
            },
        },
        {
            "name": "bazel_server_status",
            "description": "Report configured Bazel projects and whether known Bazel server JVMs are alive (read-only).",
            "inputSchema": {
                "type": "object",
                "properties": {},
                "additionalProperties": False,
            },
        },
    ]


def handle_request(manager: BazelServerManager, request: dict[str, Any]) -> dict[str, Any] | None:
    req_id = request.get("id")
    method = request.get("method")
    params = request.get("params") or {}

    if method == "notifications/initialized":
        return None
    if method == "initialize":
        client_version = params.get("protocolVersion") or PROTOCOL_VERSION
        return {
            "jsonrpc": "2.0",
            "id": req_id,
            "result": {
                "protocolVersion": client_version,
                "capabilities": {"tools": {}},
                "serverInfo": SERVER_INFO,
            },
        }
    if method == "ping":
        return {"jsonrpc": "2.0", "id": req_id, "result": {}}
    if method == "tools/list":
        return {"jsonrpc": "2.0", "id": req_id, "result": {"tools": tool_definitions(manager)}}
    if method == "tools/call":
        tool_name = params.get("name")
        arguments = params.get("arguments") or {}
        try:
            if tool_name == "bazel_server_start":
                payload = manager.start(arguments.get("project"))
            elif tool_name == "bazel_server_status":
                payload = manager.status()
            else:
                return {
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "error": {"code": -32602, "message": f"Unknown tool: {tool_name!r}"},
                }
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "content": [{"type": "text", "text": json.dumps(payload, indent=2)}],
                    "structuredContent": payload,
                    "isError": False,
                },
            }
        except Exception as exc:
            err = {"error": str(exc)}
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "content": [{"type": "text", "text": json.dumps(err)}],
                    "structuredContent": err,
                    "isError": True,
                },
            }
    if req_id is None:
        return None
    return {
        "jsonrpc": "2.0",
        "id": req_id,
        "error": {"code": -32601, "message": f"Method not found: {method!r}"},
    }


def serve_stdio(manager: BazelServerManager) -> int:
    stdin = sys.stdin.buffer
    stdout = sys.stdout.buffer
    for raw_line in stdin:
        line = raw_line.strip()
        if not line:
            continue
        try:
            request = json.loads(line.decode("utf-8"))
        except Exception as exc:
            response: dict[str, Any] | None = {
                "jsonrpc": "2.0",
                "id": None,
                "error": {"code": -32700, "message": f"Parse error: {exc}"},
            }
        else:
            response = handle_request(manager, request)
        if response is not None:
            stdout.write((json.dumps(response, separators=(",", ":")) + "\n").encode("utf-8"))
            stdout.flush()
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--project",
        action="append",
        default=[],
        metavar="NAME=PATH",
        help="Add or override a Bazel project mapping (repeatable).",
    )
    parser.add_argument(
        "--config",
        type=Path,
        help="Optional JSON file mapping project names to workspace paths.",
    )
    parser.add_argument(
        "--default-project",
        help="Default project key when a tool call omits 'project'.",
    )
    parser.add_argument(
        "--warm",
        action="append",
        default=[],
        metavar="NAME",
        help="Warm the named project's Bazel JVM in the background on startup and keep it alive (repeatable).",
    )
    parser.add_argument(
        "--keepalive-secs",
        type=float,
        default=60.0,
        help="Re-check --warm projects every N seconds and re-warm if the JVM exited (0 = warm once only).",
    )
    parser.add_argument(
        "--preload",
        action="store_true",
        default=False,
        help="Pre-load the host Bazel Skyframe analysis graph via `bbuild.py --profile release preload` after warming.",
    )
    parser.add_argument(
        "--preload-target",
        action="append",
        default=[],
        metavar="TARGET",
        help="Target passed to `bbuild.py preload` when --preload is enabled (repeatable; default: all_binaries).",
    )
    args = parser.parse_args(argv)

    repo_root = Path(__file__).resolve().parents[1]
    projects = load_projects(repo_root, args.config, args.project)
    manager = BazelServerManager(projects, default_project=args.default_project, repo_root=repo_root)
    stop_event = threading.Event()
    start_keepalive_thread(
        manager,
        args.warm,
        args.keepalive_secs,
        stop_event,
        preload=args.preload,
        preload_targets=args.preload_target,
    )
    try:
        return serve_stdio(manager)
    finally:
        stop_event.set()


if __name__ == "__main__":
    raise SystemExit(main())
