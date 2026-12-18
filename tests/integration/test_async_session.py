"""Exercise session scheduling, live export, cancellation and shutdown over stdio."""

from __future__ import annotations

import argparse
import asyncio
import json
from pathlib import Path

from engrave_mcp_testing.mcp_client import TOOLS, Client
from engrave_mcp_testing.paths import REPO_ROOT

RETIRED = {
    "score_get",
    "score_replace_measures",
    "score_query_region",
    "score_set_pitches",
    "score_generate_excerpts",
    "score_list_excerpts",
    "score_outline",
    "score_query",
    "score_read_music",
    "runtime_info",
    "runtime_configure",
    "runtime_add_font",
    "runtime_set_soundfont",
    "runtime_job",
    "score_export_start",
    "score_job_get",
    "score_job_cancel",
    "score_audio_tracks",
    "checkpoint",
    "restore_checkpoint",
    "drop_checkpoint",
}


def export(doc, path):
    return {"document": doc, "format": "musicxml", "path": str(path)}


async def eof_pipeline(args, out):
    command = [str(args.binary.resolve())]
    if args.resources:
        command += ["--resources", str(args.resources.resolve())]
    if args.soundfont:
        command += ["--soundfont", str(args.soundfont.resolve())]
    messages = [
        {
            "jsonrpc": "2.0",
            "id": 0,
            "method": "initialize",
            "params": {
                "protocolVersion": "2025-11-25",
                "capabilities": {},
                "clientInfo": {"name": "eof", "version": "1"},
            },
        },
        {"jsonrpc": "2.0", "method": "notifications/initialized", "params": {}},
    ]
    messages.extend(
        {
            "jsonrpc": "2.0",
            "id": i,
            "method": "tools/call",
            "params": {
                "name": "score_create",
                "arguments": {"template_id": "Treble_Clef"},
            },
        }
        for i in range(1, 5)
    )
    with (out / "eof-pipeline-stderr.log").open("wb") as log:
        proc = await asyncio.create_subprocess_exec(
            *command,
            stdin=asyncio.subprocess.PIPE,
            stdout=asyncio.subprocess.PIPE,
            stderr=log,
        )
        wire = b"".join((json.dumps(message) + "\n").encode() for message in messages)
        stdout, _ = await asyncio.wait_for(proc.communicate(wire), 15)
        assert proc.returncode == 0, proc.returncode
        assert {x["id"] for x in map(json.loads, stdout.splitlines())} == {
            0,
            1,
            2,
            3,
            4,
        }


async def transport_backpressure(args, out):
    command = [str(args.binary.resolve())]
    if args.resources:
        command += ["--resources", str(args.resources.resolve())]
    if args.soundfont:
        command += ["--soundfont", str(args.soundfont.resolve())]
    with (out / "backpressure-stderr.log").open("wb") as log:
        proc = await asyncio.create_subprocess_exec(
            *command,
            stdin=asyncio.subprocess.PIPE,
            stdout=asyncio.subprocess.PIPE,
            stderr=log,
        )
        initialize = {
            "jsonrpc": "2.0",
            "id": 0,
            "method": "initialize",
            "params": {
                "protocolVersion": "2025-11-25",
                "capabilities": {},
                "clientInfo": {"name": "pressure", "version": "1"},
            },
        }
        proc.stdin.write((json.dumps(initialize) + "\n").encode())
        await proc.stdin.drain()
        assert json.loads(await asyncio.wait_for(proc.stdout.readline(), 10))["id"] == 0
        proc.stdin.write(b'{"jsonrpc":"2.0","method":"notifications/initialized","params":{}}\n')
        total = 20000

        async def produce():
            for start in range(1, total + 1, 64):
                proc.stdin.write(
                    b"".join(
                        (
                            json.dumps(
                                {"jsonrpc": "2.0", "id": i, "method": "ping"},
                                separators=(",", ":"),
                            )
                            + "\n"
                        ).encode()
                        for i in range(start, min(start + 64, total + 1))
                    )
                )
                await proc.stdin.drain()

        producer = asyncio.create_task(produce())
        await asyncio.sleep(0.5)  # Deliberately leave stdout unread while the writer fills its bounded queue.
        assert not producer.done(), "input was not backpressured while stdout was unread"

        async def consume():
            seen = set()
            for _ in range(total):
                message = json.loads(await proc.stdout.readline())
                assert message["result"] == {}, message
                seen.add(message["id"])
            assert seen == set(range(1, total + 1))

        await asyncio.wait_for(asyncio.gather(producer, consume()), 45)
        proc.stdin.close()
        await asyncio.wait_for(proc.wait(), 15)
        assert proc.returncode == 0, proc.returncode
    return total


async def run(args):
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    evidence = {"binary": str(args.binary.resolve())}
    async with Client(args, out) as client:
        listed = (await client.call("tools/list", {}))["result"]["tools"]
        names = {x["name"] for x in listed}
        assert set(TOOLS) <= names and not names.intersection(RETIRED), names
        for name in RETIRED:
            response = await client.call("tools/call", {"name": name, "arguments": {}})
            assert response["error"]["code"] == -32602, (name, response)
        for name in TOOLS:
            response = await client.call("tools/call", {"name": name, "arguments": []})
            assert response["error"]["code"] == -32602, (name, response)
            result = await client.tool(name, {"__invalid__": True}, error=True)
            assert result["error"]["code"] == "InvalidArgument", result
        info = await client.tool("runtime", {})
        assert info["limits"] == {
            "input_bytes": 8388608,
            "uncompressed_file_bytes": 67108864,
            "base64_chars": 11184812,
            "batch_ops": 1024,
            "batch_insertions": 1024,
            "document_parts": 64,
            "document_staves": 128,
            "document_measures": 4096,
            "query_results": 4096,
            "output_bytes": 1073741824,
            "batch_output_bytes": 2147483648,
            "deadline_ms": 120000,
            "cancellation": "cooperative",
            "transport_request_bytes": 4194304,
        }, info["limits"]
        doc = (
            await client.tool(
                "score_open", {"path": str(REPO_ROOT / "vendor/engrave/tests/data/inputs/golden/linked_parts.mscx")}
            )
        )["document"]
        outline = await client.tool("score_read", {"document": doc, "mode": "outline"})
        base = outline["revision"]
        notes = await client.tool(
            "score_read",
            {"document": doc, "mode": "elements", "query": {"types": ["Note"]}},
        )
        note = notes["elements"][0]["id"]
        await client.tool("runtime", {"scope": "type", "type": "Note"})
        edits = [
            {
                "document": doc,
                "expected_revision": base,
                "ops": [
                    {
                        "op": "set_pitch",
                        "note": note,
                        "pitch": pitch,
                    }
                ],
            }
            for pitch in (72, 74, 76, 77)
        ]
        reads = [
            client.tool(
                "score_read",
                {"document": doc, "mode": "elements", "query": {"limit": 2}},
            )
            for _ in range(4)
        ]
        responses = await asyncio.gather(
            *(client.call("tools/call", {"name": "score_edit", "arguments": e}) for e in edits),
            *reads,
        )
        writes = [r["result"]["structuredContent"] for r in responses[:4]]
        assert sum(x["ok"] for x in writes) == 1 and all(
            x["ok"] or x["error"]["code"] == "RevisionConflict" for x in writes
        ), writes
        revision = next(x["revision"] for x in writes if x["ok"])
        assert all(x["revision"] in (base, revision) for x in responses[4:]), responses[4:]

        reference = out / "reference.musicxml"
        direct = await client.tool("score_export", export(doc, reference))
        assert direct["source_revision"] == revision and reference.stat().st_size > 0
        snapshot_path = out / "snapshot.test-slow.musicxml"
        snapshot = await client.tool(
            "score_export",
            {**export(doc, snapshot_path), "expected_revision": revision},
        )
        assert snapshot["source_revision"] == revision
        changed = await client.tool(
            "score_edit",
            {
                "document": doc,
                "expected_revision": revision,
                "ops": [{"op": "set_pitch", "note": note, "pitch": 79}],
            },
        )
        assert changed["revision"] != revision
        conflict = await client.tool(
            "score_export",
            {**export(doc, out / "stale.musicxml"), "expected_revision": revision},
            error=True,
        )
        assert conflict["error"]["code"] == "RevisionConflict"
        await client.tool("score_close", {"document": doc})
        assert snapshot_path.read_bytes() == reference.read_bytes()

        # A failed second page publication must retain its first published path
        # in the synchronous export error.
        partial_doc = (
            await client.tool(
                "score_open", {"path": str(REPO_ROOT / "vendor/engrave/tests/data/inputs/golden/linked_parts.mscx")}
            )
        )["document"]
        measure = (await client.tool("score_read", {"document": partial_doc, "mode": "outline", "include_ids": True}))[
            "outline"
        ]["measures"][0]["id"]
        await client.tool(
            "score_edit",
            {
                "document": partial_doc,
                "ops": [
                    {
                        "op": "set_break",
                        "measure": measure,
                        "kind": "page",
                        "on": True,
                    }
                ],
            },
        )
        directory = out / "partial-live"
        directory.mkdir(exist_ok=True)
        (directory / "page-0001.png").unlink(missing_ok=True)
        (directory / "page-0002.png").mkdir(exist_ok=True)
        result = await client.tool(
            "score_export",
            {"document": partial_doc, "format": "png", "path": str(directory), "options": {"dpi": 36, "last_page": 2}},
            error=True,
        )
        assert result["error"]["code"] == "Io" and len(result["error"]["published_artifacts"]) == 1, result
        assert Path(result["error"]["published_artifacts"][0]).resolve() == (directory / "page-0001.png").resolve(), (
            result
        )
        assert (directory / "page-0001.png").is_file()
        await client.tool("score_close", {"document": partial_doc})

        doc = (await client.tool("score_create", {"template_id": "Treble_Clef"}))["document"]
        if args.test_hooks:
            stall_id, stall = client.begin("tools/call", {"name": "test_owner_sleep", "arguments": {}})
            await client.proc.stdin.drain()
            for _ in range(100):
                if (await client.tool("test_owner_state", {}))["busy"]:
                    break
                await asyncio.sleep(0.01)
            else:
                raise AssertionError("owner stall did not start")
            queued_id, queued = client.begin(
                "tools/call",
                {
                    "name": "score_edit",
                    "arguments": {
                        "document": doc,
                        "ops": [{"op": "insert_measures", "count": 1}],
                    },
                },
            )
            modern_meta = {
                "io.modelcontextprotocol/protocolVersion": "2026-07-28",
                "io.modelcontextprotocol/clientCapabilities": {},
            }
            modern_queued_id, modern_queued = client.begin(
                "tools/call",
                {
                    "_meta": modern_meta,
                    "name": "score_edit",
                    "arguments": {
                        "document": doc,
                        "ops": [{"op": "insert_measures", "count": 1}],
                    },
                },
            )
            checkpoint_queued_id, checkpoint_queued = client.begin(
                "tools/call",
                {
                    "name": "score_checkpoint",
                    "arguments": {"document": doc, "action": "save", "name": "cancelled_queued"},
                },
            )
            await client.proc.stdin.drain()
            await client.notify("notifications/cancelled", {"requestId": queued_id})
            await client.notify("notifications/cancelled", {"requestId": modern_queued_id})
            await client.notify("notifications/cancelled", {"requestId": checkpoint_queued_id})
            await client.notify("notifications/cancelled", {"requestId": stall_id})
            ping = await client.call("ping", {"_meta": modern_meta})
            assert ping["result"]["resultType"] == "complete", ping
            assert not queued.done() and not modern_queued.done() and not checkpoint_queued.done()
            client.pending.pop(queued_id)
            client.pending.pop(modern_queued_id)
            client.pending.pop(checkpoint_queued_id)
            assert (await asyncio.wait_for(stall, 10))["result"]["structuredContent"]["slept_ms"] == 2000
            missing = await client.tool(
                "score_checkpoint",
                {"document": doc, "action": "restore", "name": "cancelled_queued"},
                error=True,
            )
            assert missing["error"]["code"] == "NotFound", missing

            # Cancelling a running modern 2026-07-28 call suppresses its reply
            # even when the owner finishes its work before unwinding.
            modern_stall_id, modern_stall = client.begin(
                "tools/call",
                {"_meta": modern_meta, "name": "test_owner_sleep", "arguments": {}},
            )
            await client.proc.stdin.drain()
            for _ in range(100):
                if (await client.tool("test_owner_state", {}))["busy"]:
                    break
                await asyncio.sleep(0.01)
            else:
                raise AssertionError("modern owner stall did not start")
            await client.notify("notifications/cancelled", {"requestId": modern_stall_id})
            ping = await client.call("ping", {"_meta": modern_meta})
            assert ping["result"]["resultType"] == "complete", ping
            # Waiting for an owner-thread call confirms the cancelled sleep
            # finished without emitting a response for modern_stall_id.
            outline = await client.call(
                "tools/call",
                {"_meta": modern_meta, "name": "score_read", "arguments": {"document": doc, "mode": "outline"}},
            )
            assert outline["result"]["resultType"] == "complete" and outline["result"]["structuredContent"]["ok"]
            assert not modern_stall.done()
            client.pending.pop(modern_stall_id)

            # Fill the transport's outstanding-call bound while the owner is
            # busy, then cancel queued reads and account for every response.
            _, stall = client.begin("tools/call", {"name": "test_owner_sleep", "arguments": {}})
            await client.proc.stdin.drain()
            for _ in range(100):
                if (await client.tool("test_owner_state", {}))["busy"]:
                    break
                await asyncio.sleep(0.01)
            else:
                raise AssertionError("second owner stall did not start")
            pending = [
                client.begin(
                    "tools/call",
                    {"name": "score_read", "arguments": {"document": doc, "mode": "outline"}},
                )
                for _ in range(80)
            ]
            await client.proc.stdin.drain()
            for identity, future in pending:
                if not future.done():
                    await client.notify("notifications/cancelled", {"requestId": identity})
            await asyncio.wait_for(stall, 10)
            await client.call("ping", {})
            responses = [future.result() for _, future in pending if future.done()]
            silent = [i for i, future in pending if not future.done()]
            assert silent
            for i in silent:
                client.pending.pop(i)
            codes = [x.get("error", {}).get("code") for x in responses]
            assert -32000 in codes, codes
            assert all(code in (-32000, None) for code in codes), codes
            await asyncio.wait_for(stall, 10)

        else:
            await client.tool("score_close", {"document": doc})
    await eof_pipeline(args, out)
    evidence["backpressure_responses"] = await transport_backpressure(args, out)
    evidence.update(
        retired_tools=len(RETIRED),
        concurrent_edits=4,
        concurrent_queries=4,
        export_revision=revision,
        eof_pipeline=True,
        published_artifacts_on_error=True,
        input_schema_validation=True,
        runtime_limits=info["limits"],
        status="passed",
    )
    (out / "evidence.json").write_text(json.dumps(evidence, indent=2), encoding="utf-8")
    print(json.dumps(evidence))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--resources", type=Path)
    parser.add_argument("--soundfont", type=Path)
    parser.add_argument("--test-hooks", action="store_true")
    parser.add_argument("--output", type=Path, required=True)
    asyncio.run(run(parser.parse_args()))
