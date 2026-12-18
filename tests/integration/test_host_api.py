"""Run the native S2 acceptance test and independently validate its envelopes."""

from __future__ import annotations

import argparse
import base64
import io
import json
import os
import subprocess
import zipfile
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from xml.etree import ElementTree

from engrave_mcp_testing.paths import REPO_ROOT, load_tools_by_name
from jsonschema import Draft202012Validator


def _run_shard(
    command: list[str],
    root: Path,
    shard_index: int,
    total_shards: int,
) -> tuple[int, subprocess.CompletedProcess[str]]:
    env = os.environ.copy()
    if total_shards > 1:
        env["TEST_TOTAL_SHARDS"] = str(total_shards)
        env["TEST_SHARD_INDEX"] = str(shard_index)
    else:
        env.pop("TEST_TOTAL_SHARDS", None)
        env.pop("TEST_SHARD_INDEX", None)
    result = subprocess.run(
        command,
        cwd=root,
        env=env,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    return shard_index, result


def _join_logs(parts: list[str]) -> str:
    return "".join(p if (not p or p.endswith("\n")) else f"{p}\n" for p in parts)


def _check_mix_archive(data: str, version: str, soundfont: Path) -> None:
    with zipfile.ZipFile(io.BytesIO(base64.b64decode(data, validate=True))) as archive:
        assert ElementTree.fromstring(archive.read("score.mscx")).attrib["version"] == version
        settings = json.loads(archive.read("audiosettings.json"))
    assert settings["activeSoundProfile"] == "MuseScore Basic"
    reverb = settings["aux"][0]["out"]["fxChain"]["0"]
    assert reverb["active"] is True and reverb["chainOrder"] == 0
    assert reverb["resourceMeta"]["id"] == "Muse Reverb"
    assert reverb["resourceMeta"]["type"] == "muse_plugin"
    tracks = settings["tracks"]
    assert len(tracks) == 2
    piano = next(track for track in tracks if track["instrumentId"] == "piano")
    meta = piano["in"]["resourceMeta"]
    assert meta["type"] == "fluid_soundfont" and meta["vendor"] == "Fluid"
    assert meta["id"] == meta["attributes"]["soundFontName"] == soundfont.stem
    assert meta["attributes"]["playbackSetupData"] == "keyboards.piano"
    for track in tracks:
        send = track["out"]["auxSends"][0]
        assert send["active"] is True and send["signalAmount"] == 0.17


def main() -> int:
    default_shards = min(4, max(1, os.cpu_count() or 1))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--resources", type=Path, required=True)
    parser.add_argument("--soundfont", type=Path, required=True)
    parser.add_argument("--replacement-soundfont", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--shards", type=int, default=default_shards)
    args = parser.parse_args()
    if args.shards < 1:
        parser.error("--shards must be >= 1")
    shards = args.shards
    root = REPO_ROOT
    args.output.mkdir(parents=True, exist_ok=True)
    command = [
        str(p.resolve())
        for p in (
            args.binary,
            args.resources,
            args.soundfont,
            args.replacement_soundfont,
            root / "vendor/engrave/tests/data",
        )
    ]
    if shards == 1:
        shard_results = [_run_shard(command, root, 0, 1)]
        result = shard_results[0][1]
        (args.output / "host_api.stdout.log").write_text(result.stdout, encoding="utf-8")
        (args.output / "host_api.stderr.log").write_text(result.stderr, encoding="utf-8")
    else:
        with ThreadPoolExecutor(max_workers=shards) as pool:
            futures = [pool.submit(_run_shard, command, root, i, shards) for i in range(shards)]
            shard_results = sorted((f.result() for f in futures), key=lambda item: item[0])
        stdout_parts: list[str] = []
        stderr_parts: list[str] = []
        for shard_index, result in shard_results:
            (args.output / f"host_api-shard{shard_index}.stdout.log").write_text(result.stdout, encoding="utf-8")
            (args.output / f"host_api-shard{shard_index}.stderr.log").write_text(result.stderr, encoding="utf-8")
            stdout_parts.append(result.stdout)
            stderr_parts.append(result.stderr)
        (args.output / "host_api.stdout.log").write_text(_join_logs(stdout_parts), encoding="utf-8")
        (args.output / "host_api.stderr.log").write_text(_join_logs(stderr_parts), encoding="utf-8")

    failed = False
    for shard_index, result in shard_results:
        if result.returncode:
            print(result.stderr[-10000:])
            if shards == 1:
                print(f"host_api_test exited {result.returncode}")
            else:
                print(f"host_api_test shard {shard_index}/{shards} exited {result.returncode}")
            failed = True
    if failed:
        return 1

    tools = load_tools_by_name(root)
    inputs = {name: Draft202012Validator(t["inputSchema"]) for name, t in tools.items()}

    counts: Counter[str] = Counter()
    mix_versions: set[str] = set()
    ops_examples_checked = 0
    for _, result in shard_results:
        for line in result.stdout.splitlines():
            if line.startswith("HOST_MIX_ARCHIVE "):
                archive = json.loads(line.removeprefix("HOST_MIX_ARCHIVE "))
                _check_mix_archive(archive["data"], archive["version"], args.replacement_soundfont)
                mix_versions.add(archive["version"])
                continue
            if not line.startswith("HOST_CASE "):
                continue
            case = json.loads(line[len("HOST_CASE ") :])
            name, arguments, payload = case["tool"], case["arguments"], case["result"]
            assert isinstance(payload["ok"], bool)
            if payload["ok"]:
                inputs[name].validate(arguments)
                if name == "runtime" and arguments == {"scope": "ops"}:
                    assert len(json.dumps(payload, separators=(",", ":"), ensure_ascii=False).encode()) < 6144
                    for entry in payload["ops"]:
                        assert set(entry) <= {"op", "summary", "fields", "required"}, entry
                        assert isinstance(entry["op"], str)
                        assert isinstance(entry["fields"], list)
                        assert isinstance(entry["required"], list)
                if name == "runtime" and arguments == {"scope": "ops", "op": "add_mark"}:
                    assert len(json.dumps(payload, separators=(",", ":"), ensure_ascii=False).encode()) < 5120
                if name == "runtime" and arguments == {"scope": "ops", "include_schemas": True}:
                    for entry in payload["ops"]:
                        # Each published operation schema matches its tool, and its example satisfies both
                        # the published schema and the tool's inputSchema.
                        tool = tools[entry["tool"]]["inputSchema"]
                        Draft202012Validator.check_schema(entry["schema"])
                        schema = {k: v for k, v in entry["schema"].items() if k != "$defs"}
                        items = tool["properties"]["ops"]["items"]
                        # The shared array item schema supplies type=object for every branch.
                        branches = [dict(branch, type=items["type"]) for branch in items["anyOf"]]
                        assert schema in branches or all(b in branches for b in schema.get("anyOf", [None])), entry[
                            "op"
                        ]
                        if entry["op"] == "add_mark":
                            mark_kinds = entry.get("mark_kinds")
                            assert isinstance(mark_kinds, dict) and len(mark_kinds) == 17, entry["op"]
                            assert "lyric" not in mark_kinds and "line" not in mark_kinds, mark_kinds
                            for kind, spec in mark_kinds.items():
                                assert spec.get("anchor") in {"point", "span", "point|span"}, (kind, spec)
                                assert isinstance(spec.get("fields"), dict), (kind, spec)
                            assert "other-dynamics" not in mark_kinds["dynamic"]["fields"]["value"]
                            assert all("-" not in tok for tok in mark_kinds["barline"]["fields"]["subtype"])
                            assert mark_kinds["tremolo"]["anchor"] == "point|span"
                        tool_defs = tool.get("$defs", {})
                        for key, value in entry["schema"].get("$defs", {}).items():
                            assert tool_defs[key] == value, (entry["op"], key)
                        Draft202012Validator(entry["schema"]).validate(entry["example"])
                        inputs[entry["tool"]].validate({"document": "doc-A-1", "ops": [entry["example"]]})
                        ops_examples_checked += 1
            counts[name] += 1
    required = {
        "score_open",
        "score_create",
        "score_read",
        "score_layout",
        "score_edit",
        "score_checkpoint",
        "score_close",
        "runtime",
    }
    missing_pass_shards = [
        shard_index for shard_index, result in shard_results if "host_api_test passed" not in result.stdout
    ]
    if not (required <= set(counts) <= set(tools)) or missing_pass_shards:
        raise AssertionError(f"incomplete host test output: counts={counts}, missing_pass_shards={missing_pass_shards}")
    assert mix_versions == {"5.00", "4.70"}, mix_versions
    assert ops_examples_checked > 0, "missing runtime operation examples"
    print(
        json.dumps(
            {
                "status": "passed",
                "native_exit": 0,
                "shards": shards,
                "schema_checked_responses": sum(counts.values()),
                "schema_checked_op_examples": ops_examples_checked,
                "tools": counts,
            },
            indent=2,
        )
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
