"""Exercise the MCP wire with the independent official Python MCP client."""

import argparse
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


async def main(zero_config: bool = False):
    protocol_errors = []

    class ProtocolLog(logging.Handler):
        def emit(self, record):
            if record.levelno >= logging.ERROR:
                protocol_errors.append(record.getMessage())

    logging.getLogger("mcp.client.stdio").addHandler(ProtocolLog())
    OUT.mkdir(parents=True, exist_ok=True)
    default_binary = REPO_ROOT / ("build/release/engrave-mcp.exe" if os.name == "nt" else "build/release/engrave-mcp")
    binary = Path(os.environ.get("ENGRAVE_MCP_BINARY", default_binary)).resolve()
    soundfont = (
        None
        if zero_config
        else Path(
            os.environ.get("ENGRAVE_MCP_SOUNDFONT", REPO_ROOT / ".runtime/soundfonts/FluidR3Mono_GM.sf3")
        ).resolve()
    )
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
    if zero_config:
        child_env.pop("ENGRAVE_MCP_SOUNDFONT", None)
        child_env.pop("ENGRAVE_MCP_RESOURCES", None)
        child_args = []
    else:
        child_args = ["--soundfont", str(soundfont)]
        if os.environ.get("ENGRAVE_MCP_RESOURCES"):
            child_args += ["--resources", os.environ["ENGRAVE_MCP_RESOURCES"]]
    params = StdioServerParameters(command=str(binary), args=child_args, env=child_env, cwd=str(OUT))
    report = {
        "calls": [],
        "cycles": 0,
        "binary": str(binary),
        "zero_config": zero_config,
        "soundfont": str(soundfont) if soundfont is not None else None,
        "resources": None if zero_config else os.environ.get("ENGRAVE_MCP_RESOURCES"),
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
                    text = response.content[0].text
                    assert len(text.encode()) <= 4 * 1024 * 1024
                    if not error and not (name == "score_read" and arguments.get("mode", "music") == "music"):
                        assert not text.lstrip().startswith("{"), (name, text[:120])
                    report["calls"].append({"tool": name, "error": error})
                    return payload

                info = await call("runtime", {})
                assert info["tool_revision"] == "5" and info["limits"]["transport_request_bytes"] == 4194304
                assert info["documents"] == []
                if zero_config:
                    discovered = info["capabilities"]["soundfonts"]
                    assert discovered and any(Path(sf_path).name == "FluidR3Mono_GM.sf3" for sf_path in discovered), (
                        discovered
                    )
                opened = await call(
                    "score_open", {"path": str(REPO_ROOT / "vendor/engrave/tests/data/inputs/evening.musicxml")}
                )
                doc, revision = opened["document"], opened["revision"]
                outline = await call("score_read", {"document": doc, "mode": "outline"})
                assert outline["outline"]["measure_count"] > 0 and outline["revision"] == revision
                assert outline["checkpoints"] == []
                assert all("id" not in m for m in outline["outline"]["measures"])
                notes = await call(
                    "score_read",
                    {"document": doc, "mode": "elements", "query": {"types": ["Note"]}},
                )
                note = notes["elements"][0]["id"]
                pages = await call("score_layout", {"document": doc, "mode": "pages"})
                assert len(pages["pages"]) == pages["page_count"] > 0
                description = await call("runtime", {"scope": "type", "type": "Note"})
                assert set(description) == {"ok", "scope", "type"}, description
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
                    "score_read",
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
                closed = await call("score_read", {"document": doc, "mode": "outline"}, True)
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
                    "score_read",
                    {
                        "document": sketch_doc,
                        "mode": "elements",
                        "query": {"types": ["Note", "Dynamic"], "from_offset": "0", "to_offset": "1/4"},
                    },
                )
                assert sorted(e["type"] for e in downbeat["elements"]) == ["Dynamic", "Note", "Note"]
                assert all(e["offset"] == "0" and e["measure_number"] == 1 for e in downbeat["elements"])
                top = await call(
                    "score_read",
                    {
                        "document": sketch_doc,
                        "mode": "properties",
                        "target": {"measure": 1, "note": 2},
                        "props": ["pitch"],
                    },
                )
                assert top["properties"][0]["value"] == 64
                ops = await call("runtime", {"scope": "ops", "op": "add_mark"})
                assert set(ops) == {"ok", "scope", "ops"}, ops
                assert len(json.dumps(ops, separators=(",", ":"), ensure_ascii=False).encode()) < 5120
                kinds = ops["ops"][0]["mark_kinds"]
                assert "articulation" in kinds and "dynamic" in kinds and "lyric" not in kinds, kinds
                all_ops = await call("runtime", {"scope": "ops"})
                assert len(json.dumps(all_ops, separators=(",", ":"), ensure_ascii=False).encode()) < 6144
                assert all("schema" not in entry and "fields" in entry for entry in all_ops["ops"]), all_ops
                op_names = {entry["op"] for entry in all_ops["ops"]}
                assert "add_lyrics" in op_names
                assert not ({"add_grace", "add_tie", "add_tuplet"} & op_names)
                await call("score_close", {"document": sketch_doc})

                # v5 features: pickup, musical key strings, printed bar, pitch_mode, styles,
                # excerpts_created, hex color, unified lint, batch outputs[], single-page .svg,
                # stale page purge, and minimal runtime scopes.
                v5 = await call(
                    "score_create",
                    {
                        "parts": ["bb-clarinet", "piano"],
                        "key": "Eb",
                        "meter": "4/4",
                        "tempo": 100,
                        "measures": 2,
                        "pickup": "1/4",
                        "title": "v5 Smoke",
                    },
                )
                v5_doc = v5["document"]
                v5_measures = v5["outline"]["measures"]
                assert len(v5_measures) == 3
                assert v5_measures[0]["pickup"] is True and v5_measures[0]["printed_measure"] == 0
                assert v5_measures[1]["pickup"] is False and v5_measures[1]["printed_measure"] == 1
                assert all("id" not in m for m in v5_measures)
                v5_with_ids = await call("score_read", {"document": v5_doc, "mode": "outline", "include_ids": True})
                assert all(m.get("id") for m in v5_with_ids["outline"]["measures"])
                v5_edit = await call(
                    "score_edit",
                    {
                        "document": v5_doc,
                        "ops": [
                            {"op": "write_phrase", "lanes": [{"bar": 0, "staff": 1, "content": "Bb4:q | C5:h D5:h |"}]},
                            {"op": "set_key", "bar": 2, "key": "F#m"},
                            {"op": "set_tempo", "at": {"bar": 1}, "bpm": 112},
                            {
                                "op": "add_mark",
                                "type": "dynamic",
                                "value": "f",
                                "at": {"bar": 1, "staff": 1},
                                "set": {"color": "#CC2200"},
                            },
                            {"op": "set_style", "style": "pageWidth", "value": 8.5},
                            {"op": "generate_excerpts", "parts": [1]},
                        ],
                    },
                )
                assert v5_edit.get("excerpts_created") and v5_edit["excerpts_created"][0]["part"] == 1, v5_edit
                v5_music = await call(
                    "score_read",
                    {"document": v5_doc, "bar": 0, "count": 2, "pitch_mode": "both", "format": "both"},
                )
                assert v5_music["measures"][0]["pickup"] is True and v5_music["measures"][0]["printed_measure"] == 0
                assert v5_music["staves"][0]["written_key"] != v5_music["staves"][0]["key"]
                first_note = v5_music["measures"][0]["voices"][0]["events"][0]["notes"][0]
                assert first_note["concert"] == "Bb4" and first_note["written"] == "C5", first_note
                v5_written = await call(
                    "score_read",
                    {"document": v5_doc, "bar": 0, "count": 1, "pitch_mode": "written", "format": "events"},
                )
                written_note = v5_written["measures"][0]["voices"][0]["events"][0]["notes"][0]
                assert (
                    written_note.get("written") == "C5" and "concert" not in written_note and "midi" not in written_note
                ), written_note
                # Verify printed-first events summary text on pickup score (bar 0 (measure 1)).
                v5_ev_raw = await session.call_tool(
                    "score_read", {"document": v5_doc, "bar": 0, "count": 1, "format": "events"}
                )
                assert v5_ev_raw.content[0].text.startswith("bar 0 (measure 1) ("), v5_ev_raw.content[0].text
                # Verify boxes metadata (units_per_inch=1200, visible) and MIDI_MIX_IGNORED warning.
                v5_boxes = await call(
                    "score_layout",
                    {"document": v5_doc, "mode": "boxes", "query": {"bar": 0, "count": 1, "types": ["Note"]}},
                )
                assert v5_boxes.get("units_per_inch") == 1200, v5_boxes
                assert v5_boxes["elements"] and "visible" in v5_boxes["elements"][0], v5_boxes
                v5_mix_info = await call("score_read", {"document": v5_doc, "mode": "audio_mix"})
                assert v5_mix_info["audio_mix"]["tracks"] and "bank" in v5_mix_info["audio_mix"]["tracks"][0], (
                    v5_mix_info
                )
                await call(
                    "score_edit",
                    {"document": v5_doc, "ops": [{"op": "set_mix", "tracks": [{"part": 1, "solo": True}]}]},
                )
                v5_midi = await call(
                    "score_export",
                    {"document": v5_doc, "format": "midi", "path": str(OUT / "v5-solo.mid")},
                )
                assert any(w.get("code") == "MIDI_MIX_IGNORED" for w in v5_midi["export_warnings"]), v5_midi
                v5_pages = await call("score_layout", {"document": v5_doc, "mode": "pages"})
                assert v5_pages["pages"][0]["systems"][0]["first_bar"] == 0, v5_pages
                assert v5_pages["pages"][0]["systems"][0]["first_measure"] == 1, v5_pages
                v5_styles = await call("score_read", {"document": v5_doc, "mode": "styles", "names": ["pageWidth"]})
                assert v5_styles["styles"][0]["name"] == "pageWidth", v5_styles
                v5_aliases = await call(
                    "score_read",
                    {"document": v5_doc, "mode": "elements", "query": {"types": ["TempoText", "dynamic"]}},
                )
                assert {"Tempo", "Dynamic"} <= {e["type"] for e in v5_aliases["elements"]}, v5_aliases
                assert {e["bar"] for e in v5_aliases["elements"]} == {0, 1}, v5_aliases
                assert all(e["bar"] == e["measure_number"] - 1 for e in v5_aliases["elements"]), v5_aliases
                fast_lint = await call("score_layout", {"document": v5_doc, "mode": "lint", "layout": False})
                full_lint = await call("score_layout", {"document": v5_doc, "mode": "lint"})
                assert fast_lint["ok"] and full_lint["ok"]

                # Batch outputs[] + single-page .svg + stale page purge.
                stale_dir = OUT / "v5-svg-purge"
                stale_dir.mkdir(exist_ok=True)
                stale_file = stale_dir / "page-0099.svg"
                stale_file.write_text("<svg/>", encoding="utf-8")
                single_svg = OUT / "v5-page1.svg"
                batch_pdf = OUT / "v5-batch.pdf"
                batch_pdf.write_bytes(b"original")
                collision = await call(
                    "score_export",
                    {
                        "document": v5_doc,
                        "outputs": [
                            {"format": "pdf", "path": str(batch_pdf)},
                            {"format": "pdf", "path": batch_pdf.name},
                        ],
                    },
                    error=True,
                )
                assert collision["error"]["code"] == "InvalidArgument", collision
                assert batch_pdf.read_bytes() == b"original"
                cover = stale_dir / "page-cover.svg"
                cover.write_bytes(b"cover")
                batch_out = await call(
                    "score_export",
                    {
                        "document": v5_doc,
                        "outputs": [
                            {"format": "pdf", "path": str(batch_pdf)},
                            {
                                "format": "svg",
                                "path": str(single_svg),
                                "options": {"first_page": 1, "last_page": 1},
                            },
                            {"format": "svg", "path": str(stale_dir)},
                        ],
                    },
                )
                assert len(batch_out["outputs"]) == 3
                assert batch_pdf.is_file() and single_svg.is_file()
                assert cover.read_bytes() == b"cover"
                assert not stale_file.exists() and (stale_dir / "page-0001.svg").is_file()

                # Compact runtime scopes omit overview keys and drum maps on multi-match.
                inst = await call("runtime", {"scope": "instruments", "query": "piano"})
                assert set(inst) == {"ok", "scope", "instruments"}, inst
                assert inst["instruments"] and "capabilities" not in inst
                tmpl = await call("runtime", {"scope": "templates"})
                assert set(tmpl) == {"ok", "scope", "templates"}, tmpl
                await call("score_close", {"document": v5_doc})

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
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--zero-config",
        action="store_true",
        help="Launch the packaged binary with zero CLI flags and no SoundFont/resources env overrides",
    )
    cli_args = parser.parse_args()
    asyncio.run(asyncio.wait_for(main(zero_config=cli_args.zero_config), timeout=180))
