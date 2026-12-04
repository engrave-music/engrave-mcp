"""Verify inputs authenticated by the MCP golden capture."""

import asyncio
import sys
import unittest
from pathlib import Path
from unittest import mock

from engrave_mcp_testing import golden
from engrave_mcp_testing.native_470 import GateError, compare_semantics
from engrave_mcp_testing.native_470_corpus import (
    LEGACY_ORACLE_CHORD_ELEMENTS,
    LEGACY_ORACLE_SUBTYPES,
    normalize_oracle_legacy_subtypes,
)


class TestCapturedInputProvenance(unittest.TestCase):
    def test_capture_uses_the_authenticated_converter(self):
        engine = golden.REPO_ROOT / "vendor/engrave/tests/engrave_testing/composition_fixture.py"
        self.assertEqual(Path(sys.modules["engrave_testing.composition_fixture"].__file__).resolve(), engine.resolve())

    def test_capture_refuses_unreviewed_converter_output(self):

        source = golden.FIXTURE_DIR / "created.json"
        sent = []

        async def fake_required(session, name, arguments):
            sent.append(arguments)
            return {}

        original = golden.composition_musicxml
        with mock.patch.object(golden, "required", fake_required):
            asyncio.run(golden.open_fixture(None, source))
            self.assertEqual(len(sent), 1)
            with mock.patch.object(golden, "composition_musicxml", lambda score: original(score) + "<!-- x -->"):
                with self.assertRaisesRegex(RuntimeError, "unreviewed MusicXML"):
                    asyncio.run(golden.open_fixture(None, source))
        self.assertEqual(len(sent), 1)


class TestOracleLegacySubtypeNormalization(unittest.TestCase):
    def test_mappings_are_bijective(self):
        seen_subtypes: set[tuple[str, str]] = set()
        for (item_type, legacy), canonical in LEGACY_ORACLE_SUBTYPES.items():
            self.assertTrue(item_type and legacy and canonical)
            key = (item_type, canonical)
            self.assertNotIn(key, seen_subtypes, f"duplicate canonical subtype target: {key}")
            seen_subtypes.add(key)
        self.assertEqual(len(LEGACY_ORACLE_CHORD_ELEMENTS), len(set(LEGACY_ORACLE_CHORD_ELEMENTS.values())))

    def test_normalizes_legacy_labels_and_rejects_mismatches(self):
        oracle_dump = {
            "annotations": [{"type": "Tempo", "subtype": "Tempo", "tick": 0, "track": 0, "bpm": 120}],
            "segmentElements": [{"type": "BarLine", "subtype": "Final barline", "tick": 1920, "track": 0}],
            "spanners": [{"type": "HairPin", "subtype": "Crescendo hairpin", "tick": 0, "tick2": 960}],
            "measures": [{"elements": [{"type": "LayoutBreak", "subtype": "System break", "tick": 0}]}],
            "events": [
                [
                    [
                        {
                            "kind": "chord",
                            "elements": [
                                "ChordLine:Fall",
                                "Arpeggio:Arpeggio",
                                "TremoloSingleChord:Eighth through stem",
                            ],
                            "notes": [
                                {
                                    "elements": [
                                        {
                                            "type": "Symbol",
                                            "subtype": "Right hand, 3 ranks, 8' stop + upper tremolo 8' stop + 16' stop (accordion)",
                                        }
                                    ]
                                }
                            ],
                        }
                    ]
                ]
            ],
            "excerpts": [
                {
                    "name": "Part",
                    "score": {
                        "annotations": [],
                        "segmentElements": [{"type": "BarLine", "subtype": "Single barline", "tick": 1920}],
                        "spanners": [{"type": "Slur", "subtype": "Solid", "tick": 0, "tick2": 480}],
                        "measures": [],
                        "events": [],
                    },
                }
            ],
        }
        expected = {
            "annotations": [{"type": "Tempo", "subtype": "tempo", "tick": 0, "track": 0, "bpm": 120}],
            "segmentElements": [{"type": "BarLine", "subtype": "end", "tick": 1920, "track": 0}],
            "spanners": [{"type": "HairPin", "subtype": "crescendo", "tick": 0, "tick2": 960}],
            "measures": [{"elements": [{"type": "LayoutBreak", "subtype": "line", "tick": 0}]}],
            "events": [
                [
                    [
                        {
                            "kind": "chord",
                            "elements": [
                                "ChordLine:1",
                                "Arpeggio:0",
                                "TremoloSingleChord:r8",
                            ],
                            "notes": [{"elements": [{"type": "Symbol", "subtype": "accdnRH3RanksAccordion"}]}],
                        }
                    ]
                ]
            ],
            "excerpts": [
                {
                    "name": "Part",
                    "score": {
                        "annotations": [],
                        "segmentElements": [{"type": "BarLine", "subtype": "normal", "tick": 1920}],
                        "spanners": [{"type": "Slur", "subtype": "solid", "tick": 0, "tick2": 480}],
                        "measures": [],
                        "events": [],
                    },
                }
            ],
        }
        normalized = normalize_oracle_legacy_subtypes(oracle_dump)
        compare_semantics(expected, normalized)
        self.assertEqual(oracle_dump["segmentElements"][0]["subtype"], "Final barline")

        wrong_subtype = {
            **oracle_dump,
            "segmentElements": [{"type": "BarLine", "subtype": "Double barline", "tick": 1920, "track": 0}],
        }
        with self.assertRaises(GateError):
            compare_semantics(expected, normalize_oracle_legacy_subtypes(wrong_subtype))

        unknown_subtype = {
            **oracle_dump,
            "segmentElements": [{"type": "BarLine", "subtype": "Unmapped barline", "tick": 1920, "track": 0}],
        }
        self.assertEqual(
            normalize_oracle_legacy_subtypes(unknown_subtype)["segmentElements"][0]["subtype"],
            "Unmapped barline",
        )
        with self.assertRaises(GateError):
            compare_semantics(expected, normalize_oracle_legacy_subtypes(unknown_subtype))


if __name__ == "__main__":
    unittest.main()
