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
    "score_close",
    "score_outline",
    "score_query",
    "score_read_music",
    "score_edit",
    "score_tweak_dom",
    "score_export",
    "runtime_info",
    "checkpoint",
    "restore_checkpoint",
    "drop_checkpoint",
    "runtime_configure",
]
EDIT_OPS = [
    "write_phrase",
    "enter_notes",
    "enter_drums",
    "add_grace",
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
    "add_tie",
    "add_tuplet",
    "add_mark",
    "set_break",
    "lock_systems",
    "add_part",
    "remove_part",
    "add_staff",
    "remove_staff",
    "generate_excerpts",
    "set_mix",
]
TWEAK_OPS = ["set_property", "reset_property", "set_style", "add", "add_spanner", "add_spanner_to_bar_end"]
# Under the size of the v4 flat merge plus the per-operation objects, shared $defs and mark kinds of v5.
SIZE_CAP = 40_000


def inspect_schema(node, defs):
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
    has_type = "type" in node
    has_any_of = "anyOf" in node
    assert has_type != has_any_of, node
    if has_type:
        assert isinstance(node["type"], str), node
    else:
        assert isinstance(node["anyOf"], list) and node["anyOf"], node
    if "enum" in node:
        assert has_type, node
    if node.get("type") == "array":
        assert "items" in node, node
    if "properties" in node:
        assert node.get("type") == "object" and node.get("additionalProperties") is False, node
        assert set(node.get("required", [])) <= node["properties"].keys(), node
    for prop in node.get("properties", {}).values():
        inspect_schema(prop, defs)
    for keyword in ("items", "additionalProperties", "contains", "propertyNames"):
        if keyword in node and isinstance(node[keyword], dict):
            inspect_schema(node[keyword], defs)
    for branch in node.get("anyOf", []):
        inspect_schema(branch, defs)


def check_values(validator, arguments, accepted, rejected):
    for value in accepted:
        validator.validate(arguments(value))
    for value in rejected:
        case = arguments(value)
        assert not validator.is_valid(case), case


def check_export_and_query(by_name):
    document = "doc-A-1"
    eid = "A_A"
    long_text = "A" * 4097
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
    png = {"document": document, "format": "png", "path": "pages"}
    check_values(export, lambda v: {**png, "options": {"first_page": v}}, [1, int32_max], [0, -1, None])
    check_values(export, lambda v: {**png, "options": {"last_page": v}}, [1, int32_max], [0, -1, None])
    wav = {"document": document, "format": "wav", "path": "out.wav"}
    check_values(
        export,
        lambda v: {**wav, "options": {"tracks": [v]}},
        [{"part": 1}, {"part": eid, "instrument_id": "violin", "solo": True}, {"part": 1, "chord_symbols": True}],
        [{}, {"part": 0}, {"track": 0}, {"part": 1, "track": 0}, {"part": 1, "preset": "piano"}],
    )
    check_values(export, lambda v: {**wav, "options": {"bit_depth": v}}, [0, 16, 24, 32], [8, "16", False, None])
    check_values(
        export,
        lambda v: {**wav, "options": {"tracks": [{"part": 1, "soundfont": v}]}},
        [0, int32_max, "FluidR3Mono_GM.sf3", "default"],
        [-1, 1.5, False, {}, [], None, long_text],
    )
    configure = by_name["runtime_configure"]
    check_values(configure, lambda v: {"soundfonts": [v]}, [0, "default", "piano.sf3"], [-1, None, long_text])

    query = by_name["score_query"]
    for mode in ("layout", "audio_mix", "lint", "layout_drift"):
        query.validate({"document": document, "mode": mode})
    query.validate({"document": document, "mode": "lint", "geometry": True})
    query.validate({"document": document, "mode": "layout_drift", "rebase": True})
    selector = {"measure": 1, "offset": "1/4", "staff": 1, "voice": 2, "type": "lyric", "index": 2}
    check_values(
        query,
        lambda v: {"document": document, "mode": "properties", "target": v},
        [
            eid,
            {"kind": "page", "index": 1},
            selector,
            {"measure": 1, "note": 2},
            {"part": 1},
            {"staff": 2, "type": "Staff"},
            {"owner": eid, "role": "stem"},
        ],
        [1, None, [], "A" * 33],
    )
    for bound in ("from_offset", "to_offset"):
        check_values(
            query,
            lambda v, bound=bound: {"document": document, "mode": "elements", "query": {bound: v}},
            ["0", "3/8"],
            [0, 0.5, None, [], "1" * 43],
        )
    read = by_name["score_read_music"]
    check_values(read, lambda v: {"document": document, "format": v}, ["text", "events", "both"], ["json", None, 1])
    check_values(read, lambda v: {"document": document, "cursor": v}, [1, int32_max], [0, -1, "2", None])
    assert not read.is_valid({"document": document, "measure": "1"})


def check_edit_ops(by_name):
    document = "doc-A-1"
    eid = "A_A"
    long_eid = "A" * 33
    int32_max = 2_147_483_647
    op_ref = {"from_op": 0, "item": 0}
    layout = {"kind": "page", "index": 1}
    segment = {"kind": "segment", "measure": eid, "staff": 1, "voice": 1, "tick": "0", "segment_kind": "ChordRest"}
    compact = {"measure": 2, "offset": "1/4", "staff": 1, "voice": 2}
    edit = by_name["score_edit"]
    tweak = by_name["score_tweak_dom"]

    def batch(op):
        return {"document": document, "ops": [op]}

    # Each operation belongs to exactly one tool.
    minimal = {
        "insert_measures": {"op": "insert_measures", "count": 1},
        "remove": {"op": "remove", "target": eid},
        "set_style": {"op": "set_style", "style": "pageWidth", "value": 8.5},
        "add": {"op": "add", "anchor": eid, "type": "Fermata"},
    }
    for name, op in minimal.items():
        assert edit.is_valid(batch(op)) == (name in EDIT_OPS), name
        assert tweak.is_valid(batch(op)) == (name in TWEAK_OPS), name
    check_values(edit, lambda v: {"document": document, "excerpt": v, "ops": []}, [eid], [1, None, long_eid])
    check_values(edit, lambda v: {"document": document, "include_ids": v, "ops": []}, [True, False], [1, None])
    assert not edit.is_valid({"document": document, "detail": True, "ops": []})

    position_values = [1, int32_max, eid, op_ref]
    invalid_positions = [0, -1, int32_max + 1, 1.5, False, [], long_eid, segment, layout, {"from_op": 0}]
    for tool, op, field, accepted, rejected in [
        (edit, {"op": "insert_measures", "count": 1}, "before", position_values, invalid_positions),
        (edit, {"op": "remove_measures", "last": 1}, "first", position_values, invalid_positions),
        (edit, {"op": "set_key", "measure": 1, "key": 0}, "staff", position_values, invalid_positions),
        (edit, {"op": "remove_part"}, "part", position_values, invalid_positions),
        (edit, {"op": "add_tuplet", "last": eid}, "first", [compact, segment, eid, op_ref], [layout, 1]),
        (
            edit,
            {"op": "enter_notes", "duration": "1/4", "pitches": []},
            "at",
            [compact, segment],
            [1, eid, op_ref, layout],
        ),
        (edit, {"op": "set_pitch", "note": eid}, "pitch", [0, 127, "Eb4", "C###10"], [-1, 128, 1.5, None, "toolong"]),
        (edit, {"op": "set_pitch", "note": eid, "pitch": 60}, "pitch_mode", ["concert", "written"], ["sounding", None]),
        (edit, {"op": "set_pitch", "note": eid, "pitch": 60}, "tpc", [-8, 40], [-9, 41]),
        (
            edit,
            {"op": "enter_notes", "at": compact, "duration": "1/4"},
            "pitches",
            [["Eb4"], ["C###4", {"pitch": 60, "tpc": 14}], []],
            [[60], ["toolong"], [{"pitch": 128}], [{"tpc": 14}], "Eb4"],
        ),
        (
            edit,
            {"op": "enter_drums", "at": compact, "duration": "1/4"},
            "keys",
            [[36, "d36", "d127"]],
            [[128], [-1], [None]],
        ),
        (
            edit,
            {"op": "add_grace", "principal": eid, "duration": "1/8", "pitches": ["D5"]},
            "kind",
            ["acciac", "after32"],
            ["grace8"],
        ),
        (edit, {"op": "set_break", "measure": 1, "on": True}, "kind", ["line", "nobreak"], ["column", None]),
        (edit, {"op": "insert_measures", "count": 1}, "kind", ["VBox"], ["Box", None]),
        (edit, {"op": "lock_systems"}, "mode", ["current_layout", "explicit"], ["auto", None]),
        (
            edit,
            {"op": "lock_systems"},
            "groups",
            [[{"first": 1, "last": 2}]],
            [[{"first": 1}], [{"first": 0, "last": 1}]],
        ),
        (edit, {"op": "set_mix"}, "reverb_send", [0, 0.3, 1], [-0.1, 1.1]),
        (edit, {"op": "set_mix"}, "master", [{"volume_db": -6, "balance": 0.5}], [{"gain_db": 1}, {"volume_db": 25}]),
        (
            edit,
            {"op": "set_mix"},
            "tracks",
            [[{"part": 1, "mute": True}]],
            [[{"part": 1, "soundfont": 0}], [{"track": 0}]],
        ),
        (
            tweak,
            {"op": "add_spanner", "type": "HairPin", "end": eid},
            "start",
            [compact, segment, eid, op_ref],
            [1, layout, None],
        ),
        (tweak, {"op": "add_spanner_to_bar_end", "type": "Pedal", "start": eid}, "end", [1, eid, op_ref], [0, compact]),
        (
            tweak,
            {"op": "set_property", "property": "visible", "value": False},
            "target",
            [eid, compact, segment, {"owner": eid, "role": "stem", "ordinal": 1}],
            [1, None, {"owner": eid}],
        ),
    ]:
        check_values(tool, lambda v, op=op, field=field: batch({**op, field: v}), accepted, rejected)

    # write_phrase lanes.
    lane = {"measure": 1, "content": "grace16(D4) C###4 3:2(D4:e r:e E4:e) r:h |"}
    check_values(
        edit,
        lambda v: batch({"op": "write_phrase", "lanes": v}),
        [[lane], [{**lane, "staff": 2, "voice": 2, "offset": "1/4", "pitch_mode": "written"}]],
        [[], None, [{"content": "C4"}], [{**lane, "events": []}], [{**lane, "measure": 0}]],
    )
    # add_mark: one object per mark_vocabulary kind, discriminated by type, with no props bag.
    point = {"op": "add_mark", "at": compact}
    line = {"op": "add_mark", "start": compact, "end": 2}
    for mark in [
        {**point, "type": "dynamic", "value": "mf", "scope": "staff"},
        {**point, "type": "articulation", "symbol": "staccato"},
        {**point, "type": "ornament", "symbol": "ornamentMordent"},
        {**point, "type": "text", "kind": "rehearsal_mark", "text": "A"},
        {**point, "type": "lyric", "text": "la", "verse": 64, "syllabic": "begin", "melisma_ticks": "1/4"},
        {**point, "type": "clef", "clef": "F"},
        {"op": "add_mark", "type": "barline", "at": 4, "subtype": "final"},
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
        {**point, "type": "mf"},
        {**point, "type": "dynamic", "value": "mf", "props": []},
        {**point, "type": "lyric", "text": "la", "verse": 65},
        {**point, "type": "fermata", "ornament": True},
        {**line, "type": "slur", "at": compact},
        {**point, "type": "slur"},
        {**point, "type": "barline", "subtype": "start-repeat"},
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
        tweak.validate(batch({"op": "set_property", "target": eid, "property": prop_name, "value": value}))
        tweak.validate(
            batch({"op": "add", "anchor": eid, "type": "Dynamic", "props": [{"name": prop_name, "value": value}]})
        )
    for value in [["bad"], [1.5], [True], [[1]]]:
        assert not tweak.is_valid(batch({"op": "set_property", "target": eid, "property": "endings", "value": value}))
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
        read = name in {"score_read_music", "score_outline", "score_query", "runtime_info"}
        assert tool["annotations"] == dict(
            readOnlyHint=read,
            destructiveHint=name
            in {
                "score_export",
                "score_close",
                "score_edit",
                "score_tweak_dom",
                "checkpoint",
                "restore_checkpoint",
                "drop_checkpoint",
                "runtime_configure",
            },
            idempotentHint=read,
            openWorldHint=False,
        )
        schema = tool["inputSchema"]
        assert schema["type"] == "object" and schema["additionalProperties"] is False
        assert not {"oneOf", "allOf", "anyOf"} & schema.keys()
        assert set(schema["required"]) <= schema["properties"].keys()
        assert "pattern" not in schema["properties"].get("data", {})
        Draft202012Validator.check_schema(schema)
        defs = schema.get("$defs", {})
        for definition in defs.values():
            inspect_schema(definition, defs)
        inspect_schema({k: v for k, v in schema.items() if k != "$defs"}, defs)
    by_name = {t["name"]: Draft202012Validator(t["inputSchema"]) for t in tools}
    schemas = {t["name"]: t["inputSchema"] for t in tools}
    # Each edit tool's ops are a discriminated union: one object per operation (add_mark: per mark kind) keyed by op.
    for name, expected in (("score_edit", EDIT_OPS), ("score_tweak_dom", TWEAK_OPS)):
        branches = schemas[name]["properties"]["ops"]["items"]["anyOf"]
        ops = [branch["properties"]["op"]["const"] for branch in branches]
        assert list(dict.fromkeys(ops)) == expected, ops
        assert all(branch["required"][0] == "op" for branch in branches)
    check_export_and_query(by_name)
    check_edit_ops(by_name)
    by_name["score_create"].validate({})

    phrase = next(
        branch
        for branch in schemas["score_edit"]["properties"]["ops"]["items"]["anyOf"]
        if branch["properties"]["op"]["const"] == "write_phrase"
    )
    grammar = phrase["properties"]["lanes"]["items"]["properties"]["content"]["description"]
    for term in (
        "C###4",
        "d36",
        "127",
        ":q",
        "tie",
        "~C4",
        "@1/4",
        "(elapsed=",
        "3:2",
        "|",
        "grace16",
        "after16",
        "1/32",
        "(ghost)",
    ):
        assert term in grammar, term
    # The grace defaults continue the grace sentence and close the description.
    assert "an optional duration suffix. Numbered kinds default to and require" in grammar
    assert grammar.index("Numbered kinds") < grammar.index("The two unnumbered kinds")
    assert grammar.endswith("up to 1/4.")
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
