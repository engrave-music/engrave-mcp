import json
import os
import signal
import subprocess
import sys
import time
from pathlib import Path

from engrave_mcp_testing.paths import REPO_ROOT, load_tools_json
from engrave_mcp_testing.process_client import Client, export_args

PROTOCOL_VERSION = "2025-11-25"
MODERN_VERSION = "2026-07-28"
SUPPORTED_VERSIONS = [MODERN_VERSION, PROTOCOL_VERSION, "2025-06-18"]
VERSION_KEY = "io.modelcontextprotocol/protocolVersion"
CAPABILITIES_KEY = "io.modelcontextprotocol/clientCapabilities"
CLIENT_INFO_KEY = "io.modelcontextprotocol/clientInfo"
SERVER_INFO_KEY = "io.modelcontextprotocol/serverInfo"
# The advertised tool list must match the checked-in schema exactly.
EXPECTED_TOOLS = [tool["name"] for tool in load_tools_json()]
EXPECTED_RESPONSE_IDS = [None, None, None, None, None, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10]
EXPECTED_RESPONSE_COUNT = 15
TIMEOUT_SECONDS = 45
OVERSIZED_LINE_BYTES = 4 * 1024 * 1024 + 10
DEFAULT_VALIDATION_PATH = Path("artifacts") / "transport-validation.json"


def _as_text(value: object) -> str:
    if value is None:
        return ""
    if isinstance(value, bytes):
        return value.decode("utf-8", errors="replace")
    return str(value)


def _compact(value: object) -> str:
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"))


def _response_text(response: dict) -> str:
    return json.dumps(response, ensure_ascii=False, sort_keys=True)


def _run_server(exe: str, payload: str) -> dict:
    started = time.monotonic()
    try:
        completed = subprocess.run(
            [exe]
            + (["--resources", os.environ["ENGRAVE_MCP_RESOURCES"]] if os.environ.get("ENGRAVE_MCP_RESOURCES") else []),
            input=payload.encode("utf-8"),
            timeout=TIMEOUT_SECONDS,
            capture_output=True,
        )
        return {
            "returncode": completed.returncode,
            "stdout": _as_text(completed.stdout),
            "stderr": _as_text(completed.stderr),
            "timed_out": False,
            "run_error": None,
            "duration_ms": int((time.monotonic() - started) * 1000),
        }
    except subprocess.TimeoutExpired as exc:
        return {
            "returncode": None,
            "stdout": _as_text(exc.stdout),
            "stderr": _as_text(exc.stderr),
            "timed_out": True,
            "run_error": f"timeout after {TIMEOUT_SECONDS} seconds",
            "duration_ms": int((time.monotonic() - started) * 1000),
        }
    except Exception as exc:
        return {
            "returncode": None,
            "stdout": "",
            "stderr": "",
            "timed_out": False,
            "run_error": f"{type(exc).__name__}: {exc}",
            "duration_ms": int((time.monotonic() - started) * 1000),
        }


def _parse_responses(stdout: str, label: str, failures: list[str]) -> list[dict]:
    responses: list[dict] = []
    for line_number, line in enumerate(stdout.splitlines(), 1):
        if not line.strip():
            failures.append(f"{label}: stdout line {line_number} is blank")
            continue
        try:
            value = json.loads(line)
        except json.JSONDecodeError as exc:
            failures.append(f"{label}: stdout line {line_number} is not valid JSON: {exc.msg}")
            continue
        if not isinstance(value, dict):
            failures.append(f"{label}: stdout line {line_number} is not a JSON object")
            continue
        if value.get("jsonrpc") != "2.0":
            failures.append(f"{label}: stdout line {line_number} is not a JSON-RPC 2.0 message")
        responses.append(value)
    return responses


def _error_code(response: dict) -> int | None:
    error = response.get("error")
    if not isinstance(error, dict):
        return None
    code = error.get("code")
    if type(code) is int:
        return code
    return None


def _check(failures: list[str], condition: object, message: str) -> None:
    if not condition:
        failures.append(message)


def _check_error(failures: list[str], response: dict | None, expected_code: int, label: str) -> None:
    if not isinstance(response, dict):
        failures.append(f"{label}: missing response, expected error {expected_code}")
        return
    if "error" not in response:
        failures.append(f"{label}: expected error {expected_code}, got {_response_text(response)}")
        return
    if "result" in response:
        failures.append(f"{label}: response contains both error and result")
    actual_code = _error_code(response)
    if actual_code != expected_code:
        failures.append(f"{label}: expected error {expected_code}, got {actual_code!r}")


def _check_ok(failures: list[str], response: dict | None, label: str) -> bool:
    if not isinstance(response, dict):
        failures.append(f"{label}: missing response")
        return False
    if "error" in response:
        failures.append(f"{label}: unexpected error {_response_text(response)}")
        return False
    if "result" not in response:
        failures.append(f"{label}: response has no result")
        return False
    return True


def _ids_match(actual: list, expected: list) -> bool:
    if len(actual) != len(expected):
        return False
    for got, want in zip(actual, expected):
        if want is None:
            if got is not None:
                return False
        elif type(got) is not int or got != want:
            return False
    return True


def _check_main_responses(failures: list[str], responses: list[dict]) -> list[str]:
    tool_names: list[str] = []

    _check(
        failures,
        len(responses) == EXPECTED_RESPONSE_COUNT,
        f"main stream: expected {EXPECTED_RESPONSE_COUNT} responses, got {len(responses)}",
    )

    for position, response in enumerate(responses, 1):
        _check(
            failures,
            "id" in response,
            f"main stream: response {position} has no id field",
        )

    actual_ids = [response.get("id") for response in responses]
    _check(
        failures,
        _ids_match(actual_ids, EXPECTED_RESPONSE_IDS),
        f"main stream: unexpected response ids {actual_ids!r}",
    )

    first_cases = (
        ("malformed JSON", -32700),
        ("batch", -32600),
        ("invalid boolean id", -32600),
        ("null id", -32600),
        ("float id", -32600),
    )
    for index, (label, expected_code) in enumerate(first_cases):
        if index >= len(responses):
            break
        response = responses[index]
        _check(
            failures,
            "id" in response and response.get("id") is None,
            f"main stream: {label} response id must be null",
        )
        _check_error(failures, response, expected_code, f"main stream: {label} case")

    by_id: dict[int, dict] = {}
    for response in responses:
        response_id = response.get("id")
        if type(response_id) is int:
            by_id[response_id] = response

    initialize = by_id.get(1)
    if _check_ok(failures, initialize, "id 1 (initialize)"):
        result = initialize.get("result")
        if not isinstance(result, dict):
            failures.append("id 1 (initialize): result is not an object")
        else:
            _check(
                failures,
                result.get("protocolVersion") == PROTOCOL_VERSION,
                f"id 1 (initialize): expected protocolVersion {PROTOCOL_VERSION!r}, "
                f"got {result.get('protocolVersion')!r}",
            )

    tools_response = by_id.get(3)
    if _check_ok(failures, tools_response, "id 3 (tools/list)"):
        result = tools_response.get("result")
        if not isinstance(result, dict):
            failures.append("id 3 (tools/list): result is not an object")
        else:
            tools = result.get("tools")
            if not isinstance(tools, list):
                failures.append("id 3 (tools/list): tools is not an array")
            else:
                expected_schema = load_tools_json()
                _check(
                    failures,
                    tools == expected_schema,
                    "id 3 (tools/list): registry schemas differ",
                )
                for position, tool in enumerate(tools, 1):
                    if not isinstance(tool, dict):
                        failures.append(f"id 3 (tools/list): tool {position} is not an object")
                        continue
                    name = tool.get("name")
                    if not isinstance(name, str) or not name:
                        failures.append(f"id 3 (tools/list): tool {position} has no valid name")
                    else:
                        tool_names.append(name)

                _check(
                    failures,
                    len(tools) == len(EXPECTED_TOOLS),
                    f"id 3 (tools/list): expected {len(EXPECTED_TOOLS)} tools, got {len(tools)}",
                )
                _check(
                    failures,
                    len(tool_names) == len(EXPECTED_TOOLS),
                    f"id 3 (tools/list): expected {len(EXPECTED_TOOLS)} valid names, got {len(tool_names)}",
                )
                _check(
                    failures,
                    set(tool_names) == set(EXPECTED_TOOLS),
                    f"id 3 (tools/list): expected tool names {EXPECTED_TOOLS!r}, got {tool_names!r}",
                )
                edit_tool = next(
                    (tool for tool in tools if isinstance(tool, dict) and tool.get("name") == "score_edit"), None
                )
                if edit_tool:
                    ops = edit_tool["inputSchema"]["properties"]["ops"]["items"]["anyOf"]
                    phrase = next(op for op in ops if op["properties"]["op"]["const"] == "write_phrase")
                    grammar = phrase["properties"]["lanes"]["items"]["properties"]["content"]["description"]
                    for term in (
                        "Space-separated tokens",
                        "Eb4",
                        "d36=kick",
                        "acciac/appog/grace4/16/32",
                        "after8/16/32",
                        "3:2(",
                        "|",
                        "Numbered graces use fixed value; acciac/appog default 1/8.",
                    ):
                        _check(
                            failures,
                            term in grammar,
                            f"id 3 (tools/list): write_phrase content grammar missing {term!r}",
                        )

    expected_errors = (
        (2, -32600, "tools/list before initialized"),
        (5, -32602, "unknown tool"),
        (6, -32602, "tools/call missing name"),
        (7, -32602, "tools/call non-string name"),
        (8, -32601, "unknown method"),
        (9, -32600, "repeated initialize"),
    )
    for request_id, expected_code, label in expected_errors:
        _check_error(
            failures,
            by_id.get(request_id),
            expected_code,
            f"id {request_id} ({label})",
        )

    for request_id, label in ((4, "ping after tools/list"), (10, "final ping")):
        response = by_id.get(request_id)
        if _check_ok(failures, response, f"id {request_id} ({label})"):
            _check(
                failures,
                response.get("result") == {},
                f"id {request_id} ({label}): expected empty result, got {response.get('result')!r}",
            )

    return tool_names


def _check_oversized_responses(failures: list[str], responses: list[dict]) -> None:
    _check(
        failures,
        len(responses) == 2,
        f"oversized stream: expected 2 responses, got {len(responses)}",
    )
    if not responses:
        return

    first = responses[0]
    _check(
        failures,
        "id" in first and first.get("id") is None,
        "oversized stream: oversize response id must be null",
    )
    _check_error(failures, first, -32700, "oversized stream: oversized line")

    if len(responses) < 2:
        return

    second = responses[1]
    second_id = second.get("id")
    _check(
        failures,
        "id" in second and type(second_id) is int and second_id == 99,
        f"oversized stream: second response must have id 99, got {second_id!r}",
    )
    if _check_ok(failures, second, "oversized stream: ping id 99"):
        _check(
            failures,
            second.get("result") == {},
            f"oversized stream: ping id 99 expected empty result, got {second.get('result')!r}",
        )


def _check_edge_cases(exe: str, failures: list[str]) -> dict[str, dict]:
    cases = {
        "jsonrpc-not-string": (
            '{"jsonrpc":2,"id":3,"method":"ping"}\n',
            -32600,
            "invalid or missing jsonrpc version",
        ),
        "trailing-garbage": (
            '{"jsonrpc":"2.0","id":1,"method":"ping"} garbage\n',
            -32700,
            "Parse error",
        ),
        "leading-bom": (
            '\ufeff{"jsonrpc":"2.0","id":1,"method":"ping"}\n',
            None,
            None,
        ),
    }
    records: dict[str, dict] = {}
    for label, (payload, expected_code, expected_message) in cases.items():
        result = _run_server(exe, payload)
        responses = _parse_responses(result["stdout"], label, failures) if not result["run_error"] else []
        _check(
            failures,
            not result["timed_out"] and not result["run_error"],
            f"{label}: server run failed: {result['run_error'] or 'timeout'}",
        )
        _check(failures, len(responses) == 1, f"{label}: expected one response, got {len(responses)}")
        if responses:
            response = responses[0]
            if expected_code is None:
                if _check_ok(failures, response, label):
                    _check(failures, response.get("result") == {}, f"{label}: expected empty result")
                    _check(failures, response.get("id") == 1, f"{label}: expected id 1")
            else:
                _check_error(failures, response, expected_code, label)
                error = response.get("error")
                message = error.get("message") if isinstance(error, dict) else None
                _check(
                    failures,
                    isinstance(message, str) and expected_message in message,
                    f"{label}: expected message containing {expected_message!r}, got {message!r}",
                )
        records[label] = {
            "input": payload,
            "returncode": result["returncode"],
            "responses": responses,
            "stderr": result["stderr"],
        }
    return records


def _open_client(exe: str, output: Path, version: str | None) -> Client:
    resources = Path(os.environ.get("ENGRAVE_MCP_RESOURCES", REPO_ROOT / ".runtime/assets"))
    return Client(Path(exe), resources, output, protocol_version=version)


def _check_music_round_trip(call) -> str:
    opened, opened_text = call("score_create", {})
    assert opened_text.startswith("ok") and not opened_text.startswith("{"), opened_text
    document = opened["document"]
    call(
        "score_edit",
        {
            "document": document,
            "ops": [
                {"op": "write_phrase", "lanes": [{"measure": 1, "content": "acciac(D5) C###4 3:2(D4:e E4:e F4:e)"}]}
            ],
        },
    )
    window, text = call("score_read", {"document": document, "count": 1, "include_ids": True, "format": "both"})
    assert window["score"] == "master" and window["excerpt"] is None
    assert "summary" not in window
    events = window["measures"][0]["voices"][0]["events"]
    assert events[0]["notes"][0]["concert"] == "C###4" and events[0]["notes"][0]["id"]
    assert events[0]["grace_before"][0]["duration"] == "1/8" and window["tuplets"][0]["actual"] == 3
    tuplet_id = window["tuplets"][0]["id"]
    for token in ("Bar 1#", "acciac(D5#", "C###4#", f"3:2#{tuplet_id}(D4#"):
        assert token in text, text
    return document


def _check_legacy_music(exe: str, output: Path, version: str) -> None:
    client = _open_client(exe, output, version)

    def call(name, arguments):
        result = client.rpc("tools/call", {"name": name, "arguments": arguments})["result"]
        assert not result["isError"], result
        assert set(result) == {"content", "isError", "structuredContent"}, result
        return result["structuredContent"], result["content"][0]["text"]

    try:
        document = _check_music_round_trip(call)
        reply = client.rpc(
            "tools/call", {"name": "score_read", "arguments": {"document": document, "format": "events"}}
        )
        result = reply["result"]
        data = result["structuredContent"]
        assert len(data["measures"]) > 4
        assert result["content"][0]["text"].startswith("bars 1-")
        assert len(result["content"][0]["text"].encode()) < 80
        wire_bytes = len(_compact(reply).encode())
        duplicate = {**result, "content": [{"type": "text", "text": _compact(data)}]}
        old_bytes = len(_compact({**reply, "result": duplicate}).encode())
        assert wire_bytes < 0.55 * old_bytes, (wire_bytes, old_bytes)
    finally:
        client.close()


def _check_modern_protocol(exe: str, output: Path, initialize_params: dict) -> dict:
    client = _open_client(exe, output, None)
    meta = {VERSION_KEY: MODERN_VERSION, CAPABILITIES_KEY: {}}

    def request(method, params=None):
        return client.rpc(method, {"_meta": meta, **(params or {})})

    def check_complete(result):
        assert result["resultType"] == "complete", result
        server_info = result["_meta"][SERVER_INFO_KEY]
        assert server_info["name"] == "engrave-mcp", server_info
        assert isinstance(server_info["version"], str) and server_info["version"], server_info

    def check_cache(result):
        assert result["ttlMs"] == 3600000 and result["cacheScope"] == "public", result

    def call(name, arguments, *, is_error=False):
        result = request("tools/call", {"name": name, "arguments": arguments})["result"]
        check_complete(result)
        assert result["isError"] is is_error, result
        return result["structuredContent"], result["content"][0]["text"]

    try:
        assert client.rpc("ping", {})["result"] == {}
        assert client.rpc("tools/list", {})["error"]["code"] == -32600
        legacy_call = {"name": "score_create", "arguments": {}}
        assert client.rpc("tools/call", legacy_call)["error"]["code"] == -32600

        listed = request("tools/list")["result"]
        check_complete(listed)
        check_cache(listed)
        assert [tool["name"] for tool in listed["tools"]] == EXPECTED_TOOLS
        document = _check_music_round_trip(call)
        error, _ = call(
            "score_edit", {"document": document, "ops": [{"op": "write_phrase", "lanes": "invalid"}]}, is_error=True
        )
        assert error["ok"] is False and error["error"]["code"] == "InvalidArgument", error
        path = output / "stateless.mscz"
        exported, _ = call("score_export", export_args(document, "mscz", path))
        assert exported["ok"] is True and len(exported["artifacts"]) == 1, exported
        artifact = exported["artifacts"][0]
        assert Path(artifact["path"]) == path.resolve()
        assert int(artifact["size"]) == path.stat().st_size > 0

        ping = request("ping")["result"]
        check_complete(ping)
        assert set(ping) == {"resultType", "_meta"}, ping
        discovered = request("server/discover", {"_meta": {**meta, CLIENT_INFO_KEY: {"name": "test", "version": "1"}}})[
            "result"
        ]
        check_complete(discovered)
        check_cache(discovered)
        assert discovered["supportedVersions"] == SUPPORTED_VERSIONS
        assert discovered["capabilities"] == {"tools": {}}
        assert "write_phrase" in discovered["instructions"]
        assert ping["_meta"] == listed["_meta"] == discovered["_meta"]

        for method in ("server/discover", "tools/list", "tools/call"):
            for version in ("2099-01-01", PROTOCOL_VERSION):
                extra = {"name": "runtime", "arguments": {}} if method == "tools/call" else {}
                for payload_meta in (
                    {**meta, VERSION_KEY: version},
                    {VERSION_KEY: version},
                    {VERSION_KEY: version, CLIENT_INFO_KEY: "bad", "io.modelcontextprotocol/logLevel": []},
                ):
                    response = request(method, {"_meta": payload_meta, **extra})
                    assert response["error"] == {
                        "code": -32022,
                        "message": "Unsupported protocol version",
                        "data": {"supported": SUPPORTED_VERSIONS, "requested": version},
                    }, response

        malformed = [
            ("server/discover", {}),
            ("server/discover", {"_meta": []}),
            ("ping", {"_meta": []}),
            ("tools/list", {"_meta": "bad"}),
            ("tools/call", {"_meta": [], **legacy_call}),
            ("server/discover", {"_meta": {CAPABILITIES_KEY: {}}}),
            ("ping", {"_meta": {CAPABILITIES_KEY: {}}}),
            ("tools/list", {"_meta": {CAPABILITIES_KEY: {}}}),
            ("tools/list", {"_meta": {CLIENT_INFO_KEY: {"name": "test", "version": "1"}}}),
            ("tools/list", {"_meta": {"io.modelcontextprotocol/logLevel": "info"}}),
            ("tools/list", {"_meta": {**meta, VERSION_KEY: 20260728}}),
            ("tools/list", {"_meta": {VERSION_KEY: MODERN_VERSION}}),
            ("tools/list", {"_meta": {**meta, CAPABILITIES_KEY: []}}),
            ("tools/list", {"_meta": {**meta, CLIENT_INFO_KEY: "test"}}),
            ("tools/list", {"_meta": {**meta, CLIENT_INFO_KEY: {"name": "test"}}}),
            ("tools/list", {"_meta": {**meta, CLIENT_INFO_KEY: {"name": "test", "version": 1}}}),
            ("ping", {"_meta": {**meta, "io.modelcontextprotocol/logLevel": []}}),
            ("ping", {"_meta": {**meta, "io.modelcontextprotocol/logLevel": "verbose"}}),
            ("tools/call", {"_meta": meta, "name": "runtime", "arguments": []}),
        ]
        for method, params in malformed:
            response = client.rpc(method, params)
            assert response["error"]["code"] == -32602, (method, params, response)
        check_complete(request("ping", {"_meta": {**meta, "io.modelcontextprotocol/logLevel": "info"}})["result"])

        assert client.rpc("tools/list", {})["error"]["code"] == -32600
        initialized = client.rpc("initialize", {**initialize_params, "_meta": meta})["result"]
        assert initialized["protocolVersion"] == PROTOCOL_VERSION
        assert initialized["instructions"] == discovered["instructions"]
        assert initialized["serverInfo"] == discovered["_meta"][SERVER_INFO_KEY]
        assert client.rpc("tools/list", {})["error"]["code"] == -32600
        check_complete(request("tools/list")["result"])
        client.send("notifications/initialized", {}, True)
        assert client.rpc("tools/list", {})["result"] == {"tools": listed["tools"]}
        assert client.rpc("ping", {})["result"] == {}
        assert client.rpc("tools/call", {"name": "runtime", "arguments": []})["error"]["code"] == -32602
        # Reserved modern metadata keys without protocolVersion stay rejected even after legacy init.
        for method, extra in (("ping", {}), ("tools/list", {}), ("tools/call", legacy_call)):
            response = client.rpc(method, {"_meta": {CAPABILITIES_KEY: {}}, **extra})
            assert response["error"]["code"] == -32602, (method, response)
        # Ordinary legacy _meta (such as progressToken) remains valid on legacy calls.
        assert client.rpc("ping", {"_meta": {"progressToken": "p1"}})["result"] == {}
        return {
            "discovery": discovered,
            "stateless_tool_count": len(listed["tools"]),
            "published_artifact": artifact,
            "malformed_metadata_cases": len(malformed),
        }
    finally:
        client.close()


def _check_interrupt(exe: Path, output: Path, signum: int) -> None:
    temp = output / "temp"
    temp.mkdir(parents=True, exist_ok=True)
    path = output / "interrupt.test-audio-hold.wav"
    client = Client(
        exe,
        Path(os.environ["ENGRAVE_MCP_RESOURCES"]),
        output,
        soundfont=Path(os.environ["ENGRAVE_MCP_SOUNDFONT"]),
        extra_env=dict.fromkeys(("TEMP", "TMP", "TMPDIR"), str(temp)),
        creationflags=subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0,
    )
    try:
        source = REPO_ROOT / "vendor/engrave/tests/data/inputs/golden/repeat70.mscx"
        doc = client.tool("score_open", {"path": str(source)})["document"]
        args = {"document": doc, "format": "wav", "path": str(path)}
        client.send("tools/call", {"name": "score_export", "arguments": args})
        deadline = time.monotonic() + 20
        while "AUDIO_LANE_HOLD" not in client.log_path.read_text(encoding="utf-8"):
            assert client.p.poll() is None and time.monotonic() < deadline, client.log_path.read_text()
            time.sleep(0.01)
        assert list(output.glob(".engrave-stage-*")) and list(temp.iterdir())
        # Keep stdin open so EOF cannot masquerade as handling the signal.
        client.p.send_signal(signum)
        assert client.p.wait(timeout=10) == 0
        assert not path.exists() and not list(output.glob(".engrave-stage-*"))
        assert not list(temp.iterdir()), list(temp.rglob("*"))
    finally:
        if client.p.poll() is None:
            client.p.kill()
            client.p.wait()
        client.p.stdin.close()
        client.log.close()


def _check_interrupt_shutdown(output: Path) -> None:
    exe = Path(os.environ["ENGRAVE_MCP_TEST_BINARY"])
    if os.name == "nt":
        # A CI runner may have no console. Use a hidden, isolated one so only
        # this test's process group can receive the real console event.
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = subprocess.SW_HIDE
        subprocess.run(
            [sys.executable, __file__, "--console-interrupt", str(output)],
            creationflags=subprocess.CREATE_NEW_CONSOLE,
            startupinfo=startup,
            check=True,
            timeout=45,
        )
    else:
        for signum in (signal.SIGINT, signal.SIGTERM):
            _check_interrupt(exe, output / signum.name, signum)


def main() -> int:
    if sys.argv[1:2] == ["--console-interrupt"]:
        _check_interrupt(Path(os.environ["ENGRAVE_MCP_TEST_BINARY"]), Path(sys.argv[2]), signal.CTRL_BREAK_EVENT)
        return 0
    if len(sys.argv) not in (2, 3):
        print(
            "usage: python tests/integration/test_transport.py <native-exe> [validation-json]",
            file=sys.stderr,
        )
        return 2

    exe = str(Path(sys.argv[1]).resolve())
    output_path = Path(sys.argv[2]) if len(sys.argv) == 3 else DEFAULT_VALIDATION_PATH
    output_path.parent.mkdir(parents=True, exist_ok=True)

    if os.environ.get("ENGRAVE_MCP_TEST_BINARY"):
        _check_interrupt_shutdown(output_path.resolve().parent / "interrupt")

    main_stderr_path = output_path.parent / f"{output_path.stem}.main.stderr.txt"
    oversized_stderr_path = output_path.parent / f"{output_path.stem}.oversized.stderr.txt"

    initialize_params = {
        "protocolVersion": PROTOCOL_VERSION,
        "capabilities": {},
        "clientInfo": {"name": "test", "version": "1"},
    }

    negotiated_versions = {
        "2024-11-05": PROTOCOL_VERSION,
        "2025-03-26": PROTOCOL_VERSION,
        "2025-06-18": "2025-06-18",
        PROTOCOL_VERSION: PROTOCOL_VERSION,
        MODERN_VERSION: PROTOCOL_VERSION,
        "2099-01-01": PROTOCOL_VERSION,
    }
    for requested, negotiated in negotiated_versions.items():
        request = {
            "jsonrpc": "2.0",
            "id": 1,
            "method": "initialize",
            "params": {**initialize_params, "protocolVersion": requested},
        }
        run = _run_server(exe, _compact(request) + "\n")
        assert run["returncode"] == 0, run
        reply = json.loads(run["stdout"])
        assert reply["result"]["protocolVersion"] == negotiated
        instructions = reply["result"]["instructions"]
        assert len(instructions.encode("utf-8")) <= 1500, len(instructions.encode("utf-8"))
        for term in ("9 tools", "score_read", "score_checkpoint", "score_layout", "write_phrase", "runtime"):
            assert term in instructions, term
        # Full phrase grammar lives in write_phrase.lanes[].content rather than duplicated in instructions.
        assert "Numbered graces use fixed value" not in instructions
        if requested == negotiated:
            _check_legacy_music(exe, output_path.parent / f"{output_path.stem}.{requested}", requested)

    modern = _check_modern_protocol(exe, output_path.parent / f"{output_path.stem}.{MODERN_VERSION}", initialize_params)

    main_lines = [
        '{"jsonrpc":"2.0","id":0,"method":"ping"',
        _compact([{"jsonrpc": "2.0", "id": 100, "method": "ping"}]),
        _compact({"jsonrpc": "2.0", "id": True, "method": "ping"}),
        _compact({"jsonrpc": "2.0", "id": None, "method": "ping"}),
        _compact({"jsonrpc": "2.0", "id": 1.5, "method": "ping"}),
        _compact(
            {
                "jsonrpc": "2.0",
                "id": 1,
                "method": "initialize",
                "params": initialize_params,
            }
        ),
        _compact({"jsonrpc": "2.0", "id": 2, "method": "tools/list"}),
        _compact(
            {
                "jsonrpc": "2.0",
                "method": "notifications/initialized",
                "params": {},
            }
        ),
        _compact({"jsonrpc": "2.0", "id": 3, "method": "tools/list"}),
        _compact({"jsonrpc": "2.0", "id": 4, "method": "ping"}),
        _compact(
            {
                "jsonrpc": "2.0",
                "id": 5,
                "method": "tools/call",
                "params": {"name": "not_a_real_tool", "arguments": {}},
            }
        ),
        _compact(
            {
                "jsonrpc": "2.0",
                "id": 6,
                "method": "tools/call",
                "params": {"arguments": {}},
            }
        ),
        _compact(
            {
                "jsonrpc": "2.0",
                "id": 7,
                "method": "tools/call",
                "params": {"name": 7, "arguments": {}},
            }
        ),
        _compact({"jsonrpc": "2.0", "id": 8, "method": "transport/unknown"}),
        _compact(
            {
                "jsonrpc": "2.0",
                "id": 9,
                "method": "initialize",
                "params": initialize_params,
            }
        ),
        _compact(
            {
                "jsonrpc": "2.0",
                "method": "tools/call",
                "params": {
                    "name": "score_open",
                    "arguments": {"path": "artifacts/__transport_missing__/never-open-this-file.mscz"},
                },
            }
        ),
        _compact({"jsonrpc": "2.0", "id": 10, "method": "ping"}),
    ]
    main_input = "\n".join(main_lines) + "\n"

    oversized_line = '"' + ("a" * (OVERSIZED_LINE_BYTES - 2)) + '"'
    oversized_line_bytes = len(oversized_line.encode("utf-8"))
    boundary_prefix = '{"jsonrpc":"2.0","id":99,"method":"ping","params":{"padding":"'
    boundary_suffix = '"}}'
    boundary_line = (
        boundary_prefix + "a" * (4 * 1024 * 1024 - len(boundary_prefix) - len(boundary_suffix)) + boundary_suffix
    )
    assert len(boundary_line.encode("utf-8")) == 4 * 1024 * 1024
    oversized_input = oversized_line + "\n" + boundary_line + "\n"

    failures: list[str] = []
    tool_names: list[str] = []

    main_run = _run_server(exe, main_input)
    main_stderr_path.write_text(main_run["stderr"], encoding="utf-8")

    main_responses: list[dict] = []
    if main_run["timed_out"]:
        failures.append(f"main stream: server timed out after {TIMEOUT_SECONDS} seconds")
    elif main_run["run_error"]:
        failures.append(f"main stream: {main_run['run_error']}")
    else:
        _check(
            failures,
            main_run["returncode"] == 0,
            f"main stream: expected exit code 0, got {main_run['returncode']!r}",
        )
        main_responses = _parse_responses(main_run["stdout"], "main stream", failures)
        tool_names = _check_main_responses(failures, main_responses)

    oversized_run = _run_server(exe, oversized_input)
    oversized_stderr_path.write_text(oversized_run["stderr"], encoding="utf-8")

    oversized_responses: list[dict] = []
    if oversized_run["timed_out"]:
        failures.append(f"oversized stream: server timed out after {TIMEOUT_SECONDS} seconds")
    elif oversized_run["run_error"]:
        failures.append(f"oversized stream: {oversized_run['run_error']}")
    else:
        _check(
            failures,
            oversized_run["returncode"] == 0,
            f"oversized stream: expected exit code 0, got {oversized_run['returncode']!r}",
        )
        oversized_responses = _parse_responses(oversized_run["stdout"], "oversized stream", failures)
        _check_oversized_responses(failures, oversized_responses)

    edge_cases = _check_edge_cases(exe, failures)

    main_record = {
        "input_line_count": len(main_lines),
        "returncode": main_run["returncode"],
        "timed_out": main_run["timed_out"],
        "run_error": main_run["run_error"],
        "duration_ms": main_run["duration_ms"],
        "stdout_line_count": len(main_run["stdout"].splitlines()),
        "response_count": len(main_responses),
        "response_ids": [response.get("id") for response in main_responses],
        "responses": main_responses,
        "tool_names": tool_names,
        "stderr_path": str(main_stderr_path),
        "stderr_chars": len(main_run["stderr"]),
    }

    oversized_record = {
        "oversized_line_bytes": oversized_line_bytes,
        "input_line_count": 2,
        "returncode": oversized_run["returncode"],
        "timed_out": oversized_run["timed_out"],
        "run_error": oversized_run["run_error"],
        "duration_ms": oversized_run["duration_ms"],
        "stdout_line_count": len(oversized_run["stdout"].splitlines()),
        "response_count": len(oversized_responses),
        "response_ids": [response.get("id") for response in oversized_responses],
        "responses": oversized_responses,
        "stderr_path": str(oversized_stderr_path),
        "stderr_chars": len(oversized_run["stderr"]),
    }

    validation = {
        "ok": not failures,
        "executable": exe,
        "protocol_version": PROTOCOL_VERSION,
        "expected_response_count": EXPECTED_RESPONSE_COUNT,
        "expected_response_ids": EXPECTED_RESPONSE_IDS,
        "expected_tool_names": EXPECTED_TOOLS,
        "validation_path": str(output_path),
        "main_stream": main_record,
        "oversized_stream": oversized_record,
        "edge_cases": edge_cases,
        "modern": modern,
        "failures": failures,
    }

    with output_path.open("w", encoding="utf-8", newline="\n") as handle:
        json.dump(
            validation,
            handle,
            ensure_ascii=False,
            indent=2,
            sort_keys=True,
        )
        handle.write("\n")

    if failures:
        print(
            f"transport validation failed: {len(failures)} check(s)",
            file=sys.stderr,
        )
        for failure in failures:
            print(f"- {failure}", file=sys.stderr)
        print(f"validation: {output_path}", file=sys.stderr)
        return 1

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
