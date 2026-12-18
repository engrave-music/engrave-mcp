"""Verify the standalone tool registry, schemas, and independent wire cases."""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

from engrave_mcp_testing.paths import REPO_ROOT
from jsonschema import Draft202012Validator

BUILD = REPO_ROOT / "build/release"
SUFFIX = ".exe" if os.name == "nt" else ""
NAMES = [
    "score_open",
    "score_create",
    "score_read",
    "score_layout",
    "score_edit",
    "score_checkpoint",
    "score_export",
    "score_close",
    "runtime",
]
EDIT_OPS = [
    "write_phrase",
    "set_pitch",
    "set_duration",
    "remove",
    "insert_measures",
    "remove_measures",
    "set_pickup",
    "set_meter",
    "set_key",
    "set_tempo",
    "set_repeat_barlines",
    "add_volta",
    "add_mark",
    "add_lyrics",
    "set_score_info",
    "set_break",
    "lock_systems",
    "add_part",
    "remove_part",
    "add_staff",
    "remove_staff",
    "generate_excerpts",
    "set_mix",
    "set_property",
    "reset_property",
    "set_style",
    "add",
    "add_spanner",
]
SIZE_CAP = 28_000


def inspect_schema(node, defs, *, closed_keys=None):
    """Every node is one of: a $ref into $defs, a const, a typed schema, or an anyOf of such nodes."""
    assert isinstance(node, dict), node
    forbidden = {
        "oneOf",
        "allOf",
        "unevaluatedProperties",
        "not",
        "if",
        "then",
        "else",
        "outputSchema",
        "definitions",
        "patternProperties",
        "dependentSchemas",
    }
    assert not (forbidden & node.keys()), node
    if "$ref" in node:
        assert set(node) <= {"$ref", "description"}, node
        assert node["$ref"].removeprefix("#/$defs/") in defs, node
        return
    if "const" in node:
        assert set(node) <= {"const", "description"} and isinstance(node["const"], str), node
        return
    assert "maxLength" not in node and node.get("maximum") != 2_147_483_647
    assert {"type", "properties", "enum", "anyOf", "required"} & node.keys(), node
    if "type" in node:
        # Pass A invariant: no array-typed "type": [...] anywhere in tools.json.
        assert isinstance(node["type"], str), node
    if "enum" in node:
        assert isinstance(node["enum"], list) and node["enum"], node
        # Pass A invariant: every string enum declares "type": "string".
        if any(isinstance(v, str) for v in node["enum"]):
            assert node.get("type") == "string", node
    if "anyOf" in node:
        assert isinstance(node["anyOf"], list) and node["anyOf"], node
    if node.get("type") == "array":
        assert "items" in node, node
    if "properties" in node:
        assert node.get("type", "object") == "object", node
        if closed_keys is None:
            assert node.get("additionalProperties") is False, node
        else:
            # A refinement in anyOf may only narrow keys already closed by its parent.
            assert set(node["properties"]) <= closed_keys, node
        assert set(node.get("required", [])) <= node["properties"].keys(), node
    for prop in node.get("properties", {}).values():
        inspect_schema(prop, defs)
    for keyword in ("items", "additionalProperties", "contains", "propertyNames"):
        if keyword in node and isinstance(node[keyword], dict):
            inspect_schema(node[keyword], defs)
    for branch in node.get("anyOf", []):
        keys = node["properties"].keys() if node.get("additionalProperties") is False else None
        inspect_schema(branch, defs, closed_keys=keys)


def check_values(validator, arguments, accepted, rejected):
    for value in accepted:
        validator.validate(arguments(value))
    for value in rejected:
        case = arguments(value)
        assert not validator.is_valid(case), case


def check_export_and_query(by_name):
    document = "doc-A-1"
    eid = "A_A"
    int32_max = 2_147_483_647
    export = by_name["score_export"]
    native = {"document": document, "format": "mscx", "path": "out.mscx"}
    export.validate({**native, "options": {"native_version": "4.70"}})
    check_values(
        export,
        lambda v: {**native, "options": {"native_version": "4.70", "fail_on_loss": v}},
        [False, True],
        [0, 1, "true", None],
    )
    for fmt, options in [
        ("mscx", {"native_version": "4.70", "fail_on_loss": False}),
        ("mscz", {"native_version": "4.70", "fail_on_loss": True}),
        ("midi", {"expand_repeats": False, "midi_rpns": False}),
        ("pdf", {"background": True, "first_page": 1, "last_page": 2}),
        ("svg", {"background": False, "first_page": 1, "last_page": 2}),
        ("png", {"transparent": False, "dpi": 72}),
        ("wav", {"reverb": False, "expand_repeats": True}),
        ("flac", {"bit_depth": "24"}),
        ("opus", {"bitrate_kbps": 128}),
        ("mp3", {"bitrate_kbps": 320}),
        ("musicxml", {}),
        ("mxl", {}),
        ("segment_positions", {}),
        ("measure_positions", {}),
    ]:
        export.validate({**native, "format": fmt, "options": options})
        export.validate({**native, "format": fmt, "options": {}})
    assert not export.is_valid({**native, "unknown": False})
    assert not export.is_valid({**native, "options": {"unknown": False}})
    # Retired export options must stay rejected by schema.
    for retired_opt in (
        {"midi_expand_repeats": False},
        {"use_repeats": False},
        {"master_volume_db": -6},
        {"master_balance": 0},
        {"tracks": [{"part": 1}]},
    ):
        assert not export.is_valid({**native, "options": retired_opt}), retired_opt
    # Batch outputs[] contract.
    export.validate(
        {
            "document": document,
            "outputs": [
                {"format": "pdf", "path": "out.pdf"},
                {"format": "svg", "path": "page1.svg", "options": {"first_page": 1, "last_page": 1}},
                {"format": "wav", "path": "out.wav", "options": {"expand_repeats": True}},
            ],
        }
    )
    for bad_outputs in (
        [],
        [{"format": "pdf"}],
        [{"format": "exe", "path": "x"}],
        [{"format": "pdf", "path": "a"}] * 17,
    ):
        assert not export.is_valid({"document": document, "outputs": bad_outputs}), bad_outputs
    png = {"document": document, "format": "png", "path": "pages"}
    check_values(export, lambda v: {**png, "options": {"first_page": v}}, [1, int32_max], [0, -1, None])
    check_values(export, lambda v: {**png, "options": {"last_page": v}}, [1, int32_max], [0, -1, None])
    wav = {"document": document, "format": "wav", "path": "out.wav"}
    check_values(
        export,
        lambda v: {**wav, "options": {"bit_depth": v}},
        ["float32", "16", "24", "32", 16, 24, 32],
        [0, 8, "8", False, None],
    )
    check_values(export, lambda v: {**wav, "options": {"sample_rate": v}}, [8000, 44100, 192000], [0, 7999, 192001])
    check_values(by_name["score_create"], lambda v: {"parts": ["piano"] * v}, [1, 64], [65])
    runtime = by_name["runtime"]
    for scope in ("overview", "templates", "instruments", "types", "type", "styles", "ops", "configure"):
        runtime.validate({"scope": scope})
    runtime.validate({"scope": "ops", "op": "add_mark"})
    runtime.validate({"scope": "ops", "include_schemas": True})
    assert not runtime.is_valid({"scope": "ops", "include_schemas": "yes"})
    runtime.validate({"scope": "instruments", "query": "piano", "include_drums": True})
    runtime.validate({"add_font": "font.ttf"})
    check_values(runtime, lambda v: {"soundfonts": [v]}, [0, "default", "piano.sf3"], [-1, None])
    assert not runtime.is_valid({"scope": "unknown"})

    read = by_name["score_read"]
    read.validate({"document": document})
    for mode in ("music", "outline", "elements", "properties", "audio_mix", "styles"):
        read.validate({"document": document, "mode": mode})
    read.validate({"document": document, "mode": "music", "bar": 0, "count": 2, "pitch_mode": "both"})
    read.validate({"document": document, "mode": "outline", "include_ids": True})
    read.validate({"document": document, "mode": "elements", "query": {"measure": 1, "count": 2}})
    read.validate({"document": document, "mode": "elements", "query": {"bar": 0, "count": 1}})
    read.validate({"document": document, "mode": "styles", "names": ["pageWidth"]})
    for args in [
        {"expected_revision": "1"},
        {"mode": "lint"},
        {"mode": "elements", "query": {"layout_boxes": True}},
        {"mode": "elements", "query": {"excerpt": eid}},
        {"mode": "elements", "query": {"first_measure": 1}},
        {"mode": "elements", "query": {"measure_count": 1}},
        {"mode": "elements", "query": {"from_measure": 1}},
        {"mode": "elements", "query": {"to_measure": 2}},
        {"mode": "elements", "query": {"from_tick": "0"}},
        {"mode": "elements", "query": {"to_tick": "1/4"}},
        {"mode": "layout"},
        {"mode": "page_count"},
        {"mode": "audio_tracks"},
        {"mode": "describe"},
        {"mode": "describe", "type": "Note"},
    ]:
        assert not read.is_valid({"document": document, **args}), args
    layout = by_name["score_layout"]
    for mode in ("pages", "boxes", "lint", "drift"):
        layout.validate({"document": document, "mode": mode})
    layout.validate({"document": document, "mode": "lint", "layout": False})
    layout.validate({"document": document, "mode": "lint", "layout": True})
    drift = {"document": document, "mode": "drift"}
    layout.validate({**drift, "checkpoint": "baseline"})
    layout.validate({"document": document, "mode": "boxes", "query": {"measure": 1, "count": 2}})
    layout.validate({"document": document, "mode": "boxes", "query": {"bar": 0, "count": 1}})
    for args in [
        {"mode": "pages", "expected_revision": "1"},
        {"mode": "drift", "checkpoint": "baseline", "rebase": True},
        {"mode": "boxes", "query": {"excerpt": eid}},
        {"mode": "boxes", "query": {"first_measure": 1}},
        {"mode": "boxes", "query": {"measure_count": 1}},
        {"mode": "boxes", "query": {"from_measure": 1}},
        {"mode": "boxes", "query": {"from_tick": "0"}},
    ]:
        assert not layout.is_valid({"document": document, **args}), args
    checkpoint = by_name["score_checkpoint"]
    for args in [
        {"action": "save", "name": "cp"},
        {"action": "restore", "name": "cp", "expected_revision": "2"},
        {"action": "drop", "name": "cp"},
        {"action": "list"},
    ]:
        checkpoint.validate({"document": document, **args})
    for args in [
        {},
        {"action": "clear"},
        {"action": "save", "name": "cp", "expected_revision": 2},
        {"action": "list", "unknown": True},
    ]:
        assert not checkpoint.is_valid({"document": document, **args}), args
    selector = {"measure": 1, "offset": "1/4", "staff": 1, "voice": 2, "type": "lyric", "index": 2}
    check_values(
        read,
        lambda v: {"document": document, "mode": "properties", "target": v},
        [
            eid,
            selector,
            {"bar": 0, "offset": "0"},
            {"measure": 1, "note": 2},
            {"part": 1},
            {"staff": 2, "type": "Staff"},
            {"owner": eid, "role": "stem"},
        ],
        [1, None, [], {"kind": "page", "index": 1}, {"from_op": 0, "item": 0}],
    )
    for bound in ("from_offset", "to_offset"):
        check_values(
            read,
            lambda v, bound=bound: {"document": document, "mode": "elements", "query": {bound: v}},
            ["0", "3/8", "1"],
            [0, 1, 0.5, None, []],
        )
    check_values(read, lambda v: {"document": document, "format": v}, ["text", "events", "both"], ["json", None, 1])
    check_values(
        read,
        lambda v: {"document": document, "pitch_mode": v},
        ["concert", "written", "both"],
        ["sounding", None, 1],
    )
    assert not read.is_valid({"document": document, "cursor": 1})
    assert not read.is_valid({"document": document, "measure": "1"})


def check_edit_ops(by_name):
    document = "doc-A-1"
    eid = "A_A"
    int32_max = 2_147_483_647
    op_ref = {"from_op": 0, "item": 0}
    layout = {"kind": "page", "index": 1}
    segment = {"kind": "segment", "measure": eid, "staff": 1, "voice": 1, "tick": "0", "segment_kind": "ChordRest"}
    compact = {"measure": 2, "offset": "1/4", "staff": 1, "voice": 2}
    edit = by_name["score_edit"]

    def batch(op):
        return {"document": document, "ops": [op]}

    # Musical and DOM operations can share the same batch.
    minimal = {
        "insert_measures": {"op": "insert_measures", "count": 1},
        "remove": {"op": "remove", "target": eid},
        "set_style": {"op": "set_style", "style": "pageWidth", "value": 8.5},
        "add": {"op": "add", "anchor": eid, "type": "StaffText"},
    }
    for name, op in minimal.items():
        assert edit.is_valid(batch(op)) == (name in EDIT_OPS), name
    edit.validate({"document": document, "expected_revision": "1", "ops": list(minimal.values())})
    check_values(
        edit,
        lambda v: {"document": document, "expected_revision": v, "ops": []},
        ["0", "2"],
        [0, 2, -1, "01", "x", 1.5, None],
    )
    check_values(edit, lambda v: {"document": document, "excerpt": v, "ops": []}, [eid], [1, None])
    check_values(edit, lambda v: {"document": document, "include_ids": v, "ops": []}, [True, False], [1, None])
    assert not edit.is_valid({"document": document, "detail": True, "ops": []})
    for retired in [
        {"op": "enter_notes", "at": compact, "duration": "1/4", "pitches": ["C4"]},
        {"op": "enter_drums", "at": compact, "duration": "1/4", "keys": ["d36"]},
        {"op": "add_spanner_to_bar_end", "type": "PalmMute", "start": eid, "end": 1},
        {"op": "add_grace", "principal": eid, "duration": "1/8", "pitches": ["D5"]},
        {"op": "add_tie", "note": eid},
        {"op": "add_tuplet", "first": eid, "last": eid},
    ]:
        assert not edit.is_valid(batch(retired)), retired

    position_values = [1, int32_max, eid, op_ref]
    measure_values = [*position_values, {"bar": 0}, {"bar": 1}]
    invalid_positions = [0, -1, 1.5, False, [], segment, layout, {"from_op": 0}]
    for tool, op, field, accepted, rejected in [
        (edit, {"op": "insert_measures", "count": 1}, "before", measure_values, invalid_positions),
        (edit, {"op": "remove_measures", "last": 1}, "first", measure_values, invalid_positions),
        (edit, {"op": "set_key", "measure": 1, "key": 0}, "staff", position_values, invalid_positions),
        (edit, {"op": "set_key", "bar": 1}, "key", [-7, 0, 7, "C", "Eb", "F#m", "Dm"], [-8, 8, None, []]),
        (edit, {"op": "remove_part"}, "part", position_values, invalid_positions),
        (edit, {"op": "set_tempo", "bpm": 120}, "at", [compact, eid, op_ref], [1, layout, None]),
        (edit, {"op": "set_tempo", "at": compact, "bpm": 120}, "stack", [True, False], [1, None]),
        (edit, {"op": "set_pitch", "note": eid}, "pitch", [0, 127, "Eb4", "C###10"], [-1, 128, 1.5, None]),
        (edit, {"op": "set_pitch", "note": eid, "pitch": 60}, "pitch_mode", ["concert", "written"], ["sounding", None]),
        (edit, {"op": "set_pitch", "note": eid, "pitch": 60}, "tpc", [-8, 40], [-9, 41]),
        (edit, {"op": "set_break", "measure": 1, "on": True}, "kind", ["line", "nobreak"], ["column", None]),
        (edit, {"op": "insert_measures", "count": 1}, "kind", ["VBox"], ["Box", None]),
        (edit, {"op": "lock_systems"}, "mode", ["current_layout", "explicit"], ["auto", None]),
        (
            edit,
            {"op": "lock_systems"},
            "groups",
            [[{"first": 1, "last": 2}], [{"first": {"bar": 1}, "last": {"bar": 2}}]],
            [[{"first": 1}], [{"first": 0, "last": 1}]],
        ),
        (edit, {"op": "set_mix"}, "reverb_send", [0, 0.3, 1], [-0.1, 1.1]),
        (edit, {"op": "set_mix"}, "master", [{"volume_db": -6, "balance": 0.5}], [{"gain_db": 1}, {"volume_db": 25}]),
        (
            edit,
            {"op": "set_mix"},
            "tracks",
            [
                [{"part": 1, "mute": True}],
                [{"part": 1, "soundfont": 0}],
                [{"part": 1, "soundfont": "MS Basic.sf3"}],
                [{"part": 1, "soundfont": ""}],
                [{"part": 1, "soundfont": None}],
            ],
            [[{"part": 1, "soundfont": -1}], [{"part": 1, "soundfont": True}], [{"track": 0}]],
        ),
        (
            edit,
            {"op": "add_spanner", "type": "LetRing", "end": eid},
            "start",
            [compact, eid, op_ref],
            [1, layout, None],
        ),
        (
            edit,
            {"op": "add_spanner", "type": "PalmMute", "start": eid},
            "end",
            [1, int32_max, compact, eid, op_ref],
            [0, -1, layout, None],
        ),
        (
            edit,
            {"op": "set_property", "property": "visible", "value": False},
            "target",
            [eid, compact, {"owner": eid, "role": "stem", "ordinal": 1}],
            [1, None, {"owner": eid}],
        ),
    ]:
        check_values(tool, lambda v, op=op, field=field: batch({**op, field: v}), accepted, rejected)

    # write_phrase lanes (supports measure or printed bar).
    lane = {"measure": 1, "content": "grace16(D4) C###4 3:2(D4:e r:e E4:e) r:h |"}
    check_values(
        edit,
        lambda v: batch({"op": "write_phrase", "lanes": v}),
        [
            [lane],
            [{"bar": 0, "content": "G4:q"}],
            [{**lane, "staff": 2, "voice": 2, "offset": "1/4", "pitch_mode": "written"}],
        ],
        [
            [],
            None,
            [{"measure": 1}],
            [{**lane, "events": []}],
            [{**lane, "measure": 0}],
            [{"bar": -1, "content": "C4"}],
        ],
    )
    check_values(
        edit,
        lambda v: batch({"op": "write_phrase", "lanes": [lane], "replace_tuplets": v}),
        [True, False],
        [1, "true", None],
    )
    # add_mark has 1 compact branch in tools.json (point via at, span via start+end; optional stack).
    point = {"op": "add_mark", "at": compact}
    line = {"op": "add_mark", "start": compact, "end": 2}
    for mark in [
        {**point, "type": "dynamic", "value": "mf", "scope": "staff", "stack": True},
        {
            **point,
            "type": "dynamic",
            "custom_text": "dolce",
            "set": {"visible": False, "placement": "above", "color": "#FF0000"},
        },
        {**point, "type": "clef", "clef": "treble_8vb"},
        {**point, "type": "articulation", "symbol": "staccato"},
        {**point, "type": "ornament", "symbol": "ornamentMordent"},
        {**point, "type": "text", "kind": "rehearsal_mark", "text": "A"},
        {**point, "type": "clef", "clef": "F"},
        {"op": "add_mark", "type": "barline", "at": 4, "subtype": "end"},
        {**point, "type": "tremolo", "subtype": "r16"},
        {"op": "add_mark", "type": "tremolo", "start": compact, "end": compact, "subtype": "c16"},
        {**line, "type": "hairpin", "subtype": "crescendo", "niente": True},
        {**line, "type": "pedal", "begin_hook": "hook_90"},
        {
            "op": "add_mark",
            "type": "glissando",
            "start": {"measure": 1, "note": 2},
            "end": {"measure": 1, "offset": "1/4"},
        },
    ]:
        edit.validate(batch(mark))
    for mark in [
        {**point, "type": "lyric", "text": "la"},
        {**point, "type": "lyric", "melisma_ticks": "1/4"},
        {**point, "type": "mf"},
        {**point, "type": "dynamic", "value": "mf", "props": []},
        {**point, "type": "dynamic", "value": "mf", "set": {"color": {"r": 255, "g": 0, "b": 0}}},
        {**point, "type": "fermata", "ornament": True},
        {**point, "type": "text", "kind": "unknown", "text": "A"},
        {**line, "type": "slur", "direction": "sideways"},
        {**line, "type": "pedal", "begin_hook": "bad_hook"},
        {**point, "type": "line"},
        {"op": "add_marking", "type": "dynamic", "value": "mf", "at": compact},
    ]:
        assert not edit.is_valid(batch(mark)), mark

    typed_values = [
        ("visible", True),
        ("scale", 2.5),
        ("text", "text"),
        ("endings", [-1, 2]),
        ("offset", {"x": 0.5, "y": 0}),
        ("color", {"r": 0, "g": 0, "b": 255, "a": 255}),
        ("color", None),
    ]
    for prop_name, value in typed_values:
        edit.validate(batch({"op": "set_property", "target": eid, "property": prop_name, "value": value}))
        edit.validate(
            batch({"op": "add", "anchor": eid, "type": "StaffText", "props": [{"name": prop_name, "value": value}]})
        )
    for value in [["bad"], [1.5], [True], [[1]]]:
        assert not edit.is_valid(batch({"op": "set_property", "target": eid, "property": "endings", "value": value}))
    assert not edit.is_valid({"document": document, "ops": [{"op": "remove", "target": eid}] * 1025})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--schema", type=Path, default=REPO_ROOT / "engrave_mcp/tools.json")
    parser.add_argument("--dump", type=Path, default=BUILD / f"registry_dump{SUFFIX}")
    parser.add_argument("--registry-test", type=Path, default=BUILD / f"registry_test{SUFFIX}")
    args = parser.parse_args()
    generator = REPO_ROOT / "tests/engrave_mcp_testing/generate_tool_schema.py"
    subprocess.run(
        [
            sys.executable,
            str(generator),
            "--dump",
            str(args.dump),
            "--schema",
            str(args.schema),
            "--check",
        ],
        check=True,
    )
    subprocess.run([str(args.registry_test.resolve())], check=True)
    tools = json.loads(args.schema.read_bytes())
    assert [tool["name"] for tool in tools] == NAMES
    size = len(json.dumps(tools, separators=(",", ":"), ensure_ascii=False).encode())
    assert size < SIZE_CAP, size
    for tool in tools:
        assert set(tool) == {"name", "description", "inputSchema", "annotations"}
        name = tool["name"]
        read = name in {"score_read", "score_layout"}
        assert tool["annotations"] == dict(
            readOnlyHint=read,
            destructiveHint=name
            in {
                "score_export",
                "score_close",
                "score_edit",
                "score_checkpoint",
            },
            idempotentHint=read,
            openWorldHint=False,
        )
        schema = tool["inputSchema"]
        assert schema["type"] == "object"
        # Pass A invariant: ZERO top-level anyOf on any tool's inputSchema.
        assert "anyOf" not in schema, name
        assert schema["additionalProperties"] is False
        assert set(schema.get("required", [])) <= schema["properties"].keys()
        if "expected_revision" in schema["properties"]:
            assert schema["properties"]["expected_revision"]["type"] == "string", name
        Draft202012Validator.check_schema(schema)
        defs = schema.get("$defs", {})
        if "fraction" in defs:
            assert defs["fraction"]["type"] == "string", name
        for definition in defs.values():
            inspect_schema(definition, defs)
        inspect_schema({k: v for k, v in schema.items() if k != "$defs"}, defs)
    by_name = {t["name"]: Draft202012Validator(t["inputSchema"]) for t in tools}
    schemas = {t["name"]: t["inputSchema"] for t in tools}
    assert schemas["score_read"]["properties"]["mode"]["enum"] == [
        "music",
        "outline",
        "elements",
        "properties",
        "audio_mix",
        "styles",
    ]
    assert schemas["score_layout"]["properties"]["mode"]["enum"] == ["pages", "boxes", "lint", "drift"]
    assert schemas["score_checkpoint"]["properties"]["action"]["enum"] == ["save", "restore", "drop", "list"]
    assert schemas["runtime"]["properties"]["scope"]["enum"] == [
        "overview",
        "templates",
        "instruments",
        "types",
        "type",
        "styles",
        "ops",
        "configure",
    ]
    assert "expected_revision" not in schemas["score_read"]["properties"]
    assert "expected_revision" not in schemas["score_layout"]["properties"]
    branches = schemas["score_edit"]["properties"]["ops"]["items"]["anyOf"]
    ops = [branch["properties"]["op"]["const"] for branch in branches]
    assert list(dict.fromkeys(ops)) == EDIT_OPS, ops
    assert len(branches) == len(EDIT_OPS) and ops.count("add_mark") == 1, ops
    assert all(branch["required"][0] == "op" for branch in branches)
    assert "segment" not in schemas["score_edit"]["$defs"]
    assert "pitches" not in schemas["score_edit"]["$defs"]
    branch_by_op = {branch["properties"]["op"]["const"]: branch for branch in branches}
    meter_desc = schemas["score_create"]["properties"]["meter"]["description"]
    sig_desc = branch_by_op["set_meter"]["properties"]["sig"]["description"]
    assert "4/4" in meter_desc and "Whole notes" not in meter_desc, meter_desc
    assert "4/4" in sig_desc and "Whole notes" not in sig_desc, sig_desc
    assert branch_by_op["set_tempo"]["properties"]["at"] == {"$ref": "#/$defs/ref"}
    assert branch_by_op["add_spanner"]["properties"]["end"] == {"$ref": "#/$defs/anchor"}
    check_export_and_query(by_name)
    check_edit_ops(by_name)
    by_name["score_create"].validate({})
    by_name["score_create"].validate(
        {"parts": ["voice", "piano"], "key": "F#m", "meter": "6/8", "tempo": 90, "measures": 16, "pickup": "1/8"}
    )
    by_name["score_create"].validate({"parts": ["violin"], "key": -1, "meter": "6/8", "tempo": 90, "measures": 16})
    by_name["score_edit"].validate(
        {
            "document": "doc-A-1",
            "ops": [
                {"op": "insert_measures", "count": 1},
                {"op": "write_phrase", "lanes": [{"measure": {"from_op": 0, "item": 0}, "content": "C4"}]},
                {"op": "set_score_info", "title": "A & B"},
                {"op": "add_lyrics", "at": {"measure": 1}, "text": "Hel-lo"},
                {"op": "set_break", "measure": 1, "kind": "page"},
                {"op": "add_part", "instrument_id": "violin"},
                {"op": "set_mix", "tracks": [{"part": {"from_op": 5, "item": 0}, "mute": True}]},
            ],
        }
    )

    phrase = next(
        branch
        for branch in schemas["score_edit"]["properties"]["ops"]["items"]["anyOf"]
        if branch["properties"]["op"]["const"] == "write_phrase"
    )
    grammar = phrase["properties"]["lanes"]["items"]["properties"]["content"]["description"]
    for term in (
        "Eb4",
        "d36=kick",
        "d38=snare",
        ":q(default)",
        "~C4",
        "@1/4",
        "3:2(",
        "|",
        "acciac/appog/grace4/16/32",
        "after8/16/32",
        "(ghost)",
        "Numbered graces use fixed value; acciac/appog default 1/8.",
    ):
        assert term in grammar, term
    assert "1/1200" in schemas["score_layout"]["properties"]["mode"]["description"]
    export_desc = next(t["description"] for t in tools if t["name"] == "score_export")
    assert "mix-independent" in export_desc, export_desc
    assert "replace_tuplets" in branch_by_op["write_phrase"]["properties"]
    assert "soundfont" in branch_by_op["set_mix"]["properties"]["tracks"]["items"]["properties"]
    assert not by_name["score_export"].is_valid({"document": "doc-A-1", "format": "exe", "path": "out"})
    with tempfile.TemporaryDirectory(prefix="registry-contract-") as temp:
        copy = Path(temp) / "tools.json"
        copy.write_bytes(b"[]\n")
        base = [
            sys.executable,
            str(generator),
            "--dump",
            str(args.dump),
            "--schema",
            str(copy),
        ]
        assert subprocess.run(base + ["--check"], capture_output=True).returncode != 0
        subprocess.run(base + ["--write"], check=True, capture_output=True)
        assert copy.read_bytes() == args.schema.read_bytes()
        stamp = copy.stat().st_mtime_ns
        subprocess.run(base + ["--write"], check=True, capture_output=True)
        assert copy.stat().st_mtime_ns == stamp
        subprocess.run(base + ["--check"], check=True, capture_output=True)
    print(f"tool schema passed: {len(NAMES)} handlers, {size} bytes")


if __name__ == "__main__":
    main()
