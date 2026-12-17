"""Exercise the MCP wire with the independent official Python MCP client."""

import asyncio
import json
import logging
import os
import time
import xml.etree.ElementTree as ET
from pathlib import Path

import numpy as np
import soundfile as sf
from engrave_mcp_testing.paths import REPO_ROOT, load_tools_by_name
from engrave_testing.export_formats import canonical_notes
from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

OUT = Path(os.environ.get("ENGRAVE_MCP_OUTPUT", REPO_ROOT / "artifacts/mcp-smoke")).resolve()
TOOLS = load_tools_by_name()


async def main():
    protocol_errors = []

    class ProtocolLog(logging.Handler):
        def emit(self, record):
            if record.levelno >= logging.ERROR:
                protocol_errors.append(record.getMessage())

    logging.getLogger("mcp.client.stdio").addHandler(ProtocolLog())
    OUT.mkdir(parents=True, exist_ok=True)
    default_binary = REPO_ROOT / ("build/release/engrave-mcp.exe" if os.name == "nt" else "build/release/engrave-mcp")
    binary = Path(os.environ.get("ENGRAVE_MCP_BINARY", default_binary)).resolve()
    soundfont = Path(
        os.environ.get("ENGRAVE_MCP_SOUNDFONT", REPO_ROOT / ".runtime/soundfonts/FluidR3Mono_GM.sf3")
    ).resolve()
    child_env = dict(os.environ)
    if os.environ.get("ENGRAVE_MCP_CLEAN_ENV"):
        if os.name == "nt":
            child_env = {
                "SystemRoot": os.environ["SystemRoot"],
                "PATH": str(Path(os.environ["SystemRoot"]) / "System32"),
                "TEMP": os.environ["TEMP"],
                "TMP": os.environ["TMP"],
            }
        else:
            child_env = {"PATH": "/usr/bin:/bin", "LANG": "C.UTF-8"}
    child_args = ["--soundfont", str(soundfont)]
    if os.environ.get("ENGRAVE_MCP_RESOURCES"):
        child_args += ["--resources", os.environ["ENGRAVE_MCP_RESOURCES"]]
    params = StdioServerParameters(command=str(binary), args=child_args, env=child_env, cwd=str(OUT))
    report = {
        "calls": [],
        "cycles": 0,
        "binary": str(binary),
        "soundfont": str(soundfont),
        "resources": os.environ.get("ENGRAVE_MCP_RESOURCES"),
        "output": str(OUT),
    }
    started = time.perf_counter()
    with (OUT / "stderr.log").open("w", encoding="utf-8") as errors:
        async with stdio_client(params, errlog=errors) as (read, write):
            async with ClientSession(read, write) as session:
                initialized = await session.initialize()
                assert initialized.server_info.name == "engrave-mcp"
                report["server_name"] = initialized.server_info.name
                report["protocol"] = initialized.protocol_version
                listed = await session.list_tools()
                assert {tool.name for tool in listed.tools} == set(TOOLS)

                async def call(name, arguments, error=False):
                    response = await session.call_tool(name, arguments)
                    assert bool(response.is_error) == error, response
                    payload = response.structured_content
                    assert payload["ok"] != error, payload
                    assert len(response.content[0].text.encode()) <= 4 * 1024 * 1024
                    report["calls"].append({"tool": name, "error": error})
                    return payload

                info = await call("runtime_info", {})
                assert info["tool_revision"] == "5" and info["limits"]["transport_request_bytes"] == 4194304
                assert info["documents"] == []
                opened = await call(
                    "score_open", {"path": str(REPO_ROOT / "vendor/engrave/tests/data/inputs/evening.musicxml")}
                )
                doc, revision = opened["document"], opened["revision"]
                outline = await call("score_outline", {"document": doc})
                assert outline["outline"]["measure_count"] > 0 and outline["revision"] == revision
                assert outline["checkpoints"] == []
                notes = await call(
                    "score_query",
                    {"document": doc, "mode": "elements", "query": {"types": ["Note"]}},
                )
                note = notes["elements"][0]["id"]
                pages = await call("score_layout", {"document": doc, "mode": "pages", "expected_revision": revision})
                assert len(pages["pages"]) == pages["page_count"] > 0
                description = await call("runtime_info", {"scope": "type", "type": "Note"})
                assert all("mutation" in prop for prop in description["type"]["props"])
                bad = await call("score_edit", {"document": doc, "ops": [{"op": "unknown"}]}, True)
                assert bad["error"]["code"] == "InvalidArgument"
                edited = await call(
                    "score_edit",
                    {
                        "document": doc,
                        "expected_revision": revision,
                        "ops": [
                            {
                                "op": "set_pitch",
                                "note": note,
                                "pitch": 74,
                            }
                        ],
                    },
                )
                properties = await call(
                    "score_query",
                    {
                        "document": doc,
                        "mode": "properties",
                        "target": note,
                        "props": ["pitch"],
                    },
                )
                assert properties["properties"][0]["value"] == 74

                async def export(kind, options, destination):
                    value = await call(
                        "score_export",
                        {
                            "document": doc,
                            "format": options.get("format") or options["position_kind"] + "_positions",
                            "path": destination["path"],
                        },
                    )
                    assert value["source_revision"] == edited["revision"]
                    return value

                for fmt, ext in (
                    ("musicxml", "musicxml"),
                    ("mxl", "mxl"),
                    ("midi", "mid"),
                    ("mscz", "mscz"),
                ):
                    path = OUT / f"score.{ext}"
                    result = await export("score", {"format": fmt}, {"kind": "file", "path": str(path)})
                    assert (
                        len(result["artifacts"]) == 1 and int(result["artifacts"][0]["size"]) == path.stat().st_size > 0
                    )
                for fmt in ("pdf", "png", "svg"):
                    if fmt == "pdf":
                        path = OUT / "score.pdf"
                        destination = {"kind": "file", "path": str(path)}
                    else:
                        path = OUT / f"{fmt}-pages"
                        path.mkdir(exist_ok=True)
                        destination = {"kind": "directory", "path": str(path)}
                    result = await export("render", {"format": fmt}, destination)
                    assert result["artifacts"] and all(
                        Path(a["path"]).stat().st_size == int(a["size"]) > 0 for a in result["artifacts"]
                    )
                positions = OUT / "positions.json"
                await export(
                    "positions",
                    {"position_kind": "measure"},
                    {"kind": "file", "path": str(positions)},
                )
                assert json.loads(positions.read_text(encoding="utf-8"))["elements"]
                audio = OUT / "score.wav"
                await export("audio", {"format": "wav"}, {"kind": "file", "path": str(audio)})
                root = ET.parse(OUT / "score.musicxml").getroot()
                assert root.findall("part") and root.findall(".//note/pitch")

                # Reopen both native and compressed interchange files and compare exported notes.

                for extension in ("mscz", "mxl"):
                    restored = await call("score_open", {"path": str(OUT / f"score.{extension}")})
                    path = OUT / f"reopened-{extension}.musicxml"
                    await call(
                        "score_export",
                        {
                            "document": restored["document"],
                            "format": "musicxml",
                            "path": str(path),
                        },
                    )
                    assert canonical_notes(OUT / "score.musicxml") == canonical_notes(path)
                    await call("score_close", {"document": restored["document"]})
                await call("score_close", {"document": doc})
                closed = await call("score_outline", {"document": doc}, True)
                assert closed["error"]["code"] == "NotFound"

                # What the outline and a query report addresses the same notes back, without element IDs.
                sketch = await call("score_create", {"template_id": "Treble_Clef"})
                sketch_doc = sketch["document"]
                first_part = sketch["outline"]["parts"][0]
                assert first_part["part"] == 1 and first_part["staves"][0]["part"] == 1
                assert all(s["measure"] == 1 and s["offset"] == "0" for s in sketch["outline"]["signatures"])
                await call(
                    "score_edit",
                    {
                        "document": sketch_doc,
                        "ops": [
                            {"op": "write_phrase", "lanes": [{"measure": 1, "content": "[C4 Eb4]:q"}]},
                            {"op": "add_mark", "type": "dynamic", "value": "mf", "at": {"measure": 1}},
                            {"op": "set_pitch", "note": {"measure": 1, "pitch": "Eb4"}, "pitch": "E4"},
                        ],
                    },
                )
                downbeat = await call(
                    "score_query",
                    {
                        "document": sketch_doc,
                        "mode": "elements",
                        "query": {"types": ["Note", "Dynamic"], "from_offset": "0", "to_offset": "1/4"},
                    },
                )
                assert sorted(e["type"] for e in downbeat["elements"]) == ["Dynamic", "Note", "Note"]
                assert all(e["offset"] == "0" and e["measure_number"] == 1 for e in downbeat["elements"])
                top = await call(
                    "score_query",
                    {
                        "document": sketch_doc,
                        "mode": "properties",
                        "target": {"measure": 1, "note": 2},
                        "props": ["pitch"],
                    },
                )
                assert top["properties"][0]["value"] == 64
                ops = await call("runtime_info", {"scope": "ops", "op": "add_mark"})
                kinds = [kind["properties"]["type"]["const"] for kind in ops["ops"][0]["schema"]["anyOf"]]
                assert "articulation" in kinds and "dynamic" in kinds and "lyric" not in kinds, kinds
                all_ops = await call("runtime_info", {"scope": "ops"})
                assert "add_lyrics" in {entry["op"] for entry in all_ops["ops"]}
                await call("score_close", {"document": sketch_doc})
                for _ in range(20):
                    item = await call("score_create", {"template_id": "Treble_Clef"})
                    await call("score_close", {"document": item["document"]})
                    report["cycles"] += 1
    assert not protocol_errors, protocol_errors
    report["seconds"] = round(time.perf_counter() - started, 3)
    assert "ERROR:" not in (OUT / "stderr.log").read_text(encoding="utf-8")

    samples, rate = sf.read(OUT / "score.wav", always_2d=True)
    assert rate == 44100 and samples.shape[1] == 2 and np.isfinite(samples).all() and np.max(np.abs(samples)) > 0.01
    report["audio"] = {
        "rate": rate,
        "seconds": len(samples) / rate,
        "peak": float(np.max(np.abs(samples))),
    }
    report["status"] = "passed"
    (OUT / "validation.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps({k: v for k, v in report.items() if k != "calls"}))


if __name__ == "__main__":
    asyncio.run(asyncio.wait_for(main(), timeout=180))
