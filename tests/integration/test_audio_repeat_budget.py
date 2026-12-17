"""Check repeat-aware audio duration and exact encoder quotas on live WAV exports."""

from __future__ import annotations

import argparse
import asyncio
import json
import math
from pathlib import Path

from engrave_mcp_testing.audio_budget import live_budget
from engrave_mcp_testing.mcp_client import Client

REPEAT_FIXTURE_MUSICXML = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE score-partwise PUBLIC "-//Recordare//DTD MusicXML 4.0 Partwise//EN" "http://www.musicxml.org/dtds/partwise.dtd">
<score-partwise version="4.0">
  <part-list>
    <score-part id="P1">
      <part-name>RepeatFixture</part-name>
      <midi-instrument id="P1-I1">
        <midi-channel>1</midi-channel>
        <midi-program>1</midi-program>
      </midi-instrument>
    </score-part>
  </part-list>
  <part id="P1">
    <measure number="1">
      <attributes>
        <divisions>1</divisions>
        <key><fifths>0</fifths></key>
        <time><beats>4</beats><beat-type>4</beat-type></time>
        <clef><sign>G</sign><line>2</line></clef>
      </attributes>
      <barline location="left">
        <bar-style>heavy-light</bar-style>
        <repeat direction="forward"/>
      </barline>
      <note>
        <pitch><step>C</step><octave>4</octave></pitch>
        <duration>4</duration>
        <voice>1</voice>
        <type>whole</type>
      </note>
    </measure>
    <measure number="2">
      <note>
        <pitch><step>E</step><octave>4</octave></pitch>
        <duration>4</duration>
        <voice>1</voice>
        <type>whole</type>
      </note>
      <barline location="right">
        <bar-style>light-heavy</bar-style>
        <repeat direction="backward"/>
      </barline>
    </measure>
  </part>
</score-partwise>
"""


async def capture(args, repeats):
    xml = REPEAT_FIXTURE_MUSICXML.replace('direction="backward"', f'direction="backward" times="{repeats}"')
    source = (args.output / f"repeat-{repeats}.musicxml").resolve()
    source.write_text(xml, encoding="utf-8")
    snapshot = (args.output / f"repeat-{repeats}.mscz").resolve()
    async with Client(args, args.output) as client:
        doc = (await client.tool("score_open", {"path": str(source)}))["document"]
        duration = (await client.tool("score_read", {"document": doc, "mode": "outline"}))["outline"]["duration"]
        await client.tool(
            "score_export",
            {"document": doc, "format": "mscz", "path": str(snapshot)},
        )
        if repeats == 1000:
            no_repeat = (args.output / "no-repeat-live.wav").resolve()
            await client.tool(
                "score_export",
                {"document": doc, "format": "wav", "path": str(no_repeat), "options": {"expand_repeats": False}},
            )
            assert 0 < no_repeat.stat().st_size < 1024**3
            repeated = (args.output / "repeated-live.wav").resolve()
            failed = await client.tool(
                "score_export",
                {"document": doc, "format": "wav", "path": str(repeated), "options": {"expand_repeats": True}},
                error=True,
            )
            assert failed["error"]["code"] == "ResourceLimit" and not repeated.exists(), failed
        await client.tool("score_close", {"document": doc})
    return snapshot, duration


async def capture_mid_measure_end(args):
    # The extra 2/4 bar puts the unexpanded end inside the next expanded 4/4
    # bar. Cover this duration edge case with the encoder's actual file cap.
    xml = REPEAT_FIXTURE_MUSICXML.replace('direction="backward"', 'direction="backward" times="1000"')
    extra = """    <measure number="3">
      <attributes><time><beats>2</beats><beat-type>4</beat-type></time></attributes>
      <note><rest/><duration>2</duration><voice>1</voice><type>half</type></note>
    </measure>
"""
    xml = xml.replace("  </part>\n</score-partwise>", extra + "  </part>\n</score-partwise>")
    source = (args.output / "mid-measure.musicxml").resolve()
    snapshot = (args.output / "mid-measure.mscz").resolve()
    output = (args.output / "mid-measure-live.wav").resolve()
    source.write_text(xml, encoding="utf-8")
    async with Client(args, args.output) as client:
        doc = (await client.tool("score_open", {"path": str(source)}))["document"]
        await client.tool(
            "score_export",
            {"document": doc, "format": "mscz", "path": str(snapshot)},
        )
        await client.tool(
            "score_export",
            {"document": doc, "format": "wav", "path": str(output), "options": {"expand_repeats": False}},
        )
        await client.tool("score_close", {"document": doc})
    return snapshot, output.stat().st_size


def projection(seconds):
    # Legacy conservative projection, used only to choose generous test budgets:
    # stereo 32-bit WAV, rounding slack, playback tail and header slack.
    return math.ceil((seconds + 3.5) * 44100) * 8 + 4096


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--resources", type=Path, required=True)
    parser.add_argument("--soundfont", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    large, large_duration = asyncio.run(capture(args, 1000))
    short, expanded_duration = asyncio.run(capture(args, 4))
    mid_measure, mid_measure_size = asyncio.run(capture_mid_measure_end(args))
    assert large_duration == 4000 and expanded_duration == 16, (
        large_duration,
        expanded_duration,
    )

    results = {
        "live_no_repeat_bytes": (args.output / "no-repeat-live.wav").stat().st_size,
        "live_expanded_seconds": large_duration,
    }
    for repeats, seconds in ((False, 4), (True, expanded_duration)):
        options = {"format": "wav", "expand_repeats": repeats}
        expected = projection(seconds)
        produced = live_budget(args, short, options, expected, "success")
        rejected = live_budget(args, short, options, produced["output_bytes"] - 1, "ResourceLimit")
        assert "audio intermediate byte limit exceeded" in rejected["message"], rejected
        # WAV is uncompressed: at most half a second of rounding, 4096 header
        # bytes, and one millisecond for the engine's time truncation.
        difference = expected - produced["output_bytes"]
        assert 0 <= difference <= math.ceil(0.501 * 44100) * 8 + 4096, (
            expected,
            produced,
        )
        results["repeats" if repeats else "no_repeats"] = {
            "seconds": seconds,
            "projected_bytes": expected,
            "encoded_bytes": produced["output_bytes"],
            "projection_minus_encoded": difference,
            "one_byte_below_encoded_size": rejected["result"],
        }
    # Use the actual captured 1000-repeat snapshot with a budget that fits
    # its unexpanded WAV and is far below the expanded projection.
    results["large_no_repeat_bounded"] = live_budget(
        args,
        large,
        {"format": "wav", "expand_repeats": False},
        projection(4),
        "success",
    )
    results["mid_measure_no_repeat_at_encoded_size"] = live_budget(
        args,
        mid_measure,
        {"format": "wav", "expand_repeats": False},
        mid_measure_size,
        "success",
    )
    # The engine must stop one byte below the actual extent and deliver no
    # bytes to the sink, independent of measure boundaries or duration estimates.
    results["mid_measure_engine_overrun"] = live_budget(
        args,
        mid_measure,
        {"format": "wav", "expand_repeats": False},
        mid_measure_size - 1,
        "ResourceLimit",
    )
    assert "audio intermediate byte limit exceeded" in results["mid_measure_engine_overrun"]["message"]
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    main()
