export module engrave_mcp.registry;

import engrave_mcp.json;
import loia.core;
import loia.text;

export namespace music::api {

// Published in this order: phrase_grammar ends on the grace sentence that phrase_grace_defaults continues, and
// phrase_markings_note closes the description.
inline constexpr auto phrase_grace_defaults =
    "Numbered kinds default to and require the reciprocal of their number (1/4, 1/8, 1/16 or 1/32). "
    "The two unnumbered kinds default to 1/8 and accept any standard note value up to 1/4.";
inline constexpr auto phrase_markings_note =
    "Pass companion markings in the top-level markings array to attach dynamics, articulations, lyrics, slurs and other markings "
    "atomically after lanes.";
inline constexpr auto phrase_grammar =
    "Give each lane a whitespace-separated content string. Use Eb4, F#5 or C###4 for pitches (up to three # or b), d36 for a drum key (0 "
    "through 127), r for a rest, and [C4 E4 G4] for a chord. Use [C4~ E4] for selective outgoing ties, ~ after a note or chord for a full "
    "outgoing tie, and leading ~ (~C4, [~C4 E4], ~[C4 E4]) for incoming ties from the preceding event (rests and graces cannot be tied). "
    "Duration suffixes are :w :h :q :e :s :32 :64 (whole through 64th), with up to two dots (:q. or :h..), or positive fractions "
    "such as :3/8 whose reduced denominator is a power of two up to 1024 (use tuplets for triplets). Main events default to :q. "
    "Use | to check a measure boundary, @<fraction> (e.g. @1/4) to seek forward to a bar-local offset, and 3:2(A4:e G4:e F4:e) for an "
    "actual:normal tuplet (tuplets may nest). Append (elapsed=<fraction>) after an event to assert its elapsed duration. Attach "
    "before-graces as acciac(D5) appog(E5) grace4(F5) grace16(G5) grace32(A5) before a main chord and after-graces as after8(D5) "
    "after16(E5) after32(F5) after it. Each grace accepts a single note or bracketed chord and an optional duration suffix.";

Json declared_tools();

enum class HandlerId {
    OPEN,
    CREATE,
    CLOSE,
    OUTLINE,
    QUERY,
    READ_MUSIC,
    EDIT,
    EXPORT,
    RUNTIME_INFO,
    CHECKPOINT,
    RESTORE_CHECKPOINT,
    DROP_CHECKPOINT,
    WRITE_PHRASE,
    CONFIGURE,
    COUNT
};

// Known-tool decode failures return the error envelope with MCP isError=true;
// unknown tools remain JSON-RPC invalid parameters. structuredContent is the
// authoritative envelope; the text representation remains bounded by transport.
struct ToolSpec {
    loia::StrView name;
    HandlerId handler;
    loia::String description() const;
    const Json &input_schema() const;
};

loia::Span<const ToolSpec> registry() noexcept;
const ToolSpec *find_tool(loia::StrView name) noexcept;
Json tools_json();

// The schema table (declared_tools) and the handler table are written separately;
// returns an error unless they name the same tools exactly once.
[[nodiscard]] loia::Expected<void, loia::StrView> validate_registry() noexcept;

} // namespace music::api
