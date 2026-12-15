export module engrave_mcp.registry;

import engrave_mcp.json;
import loia.core;
import loia.text;

export namespace music::api {

// The phrase grammar a write_phrase lane's content follows: phrase_grammar ends on the grace sentence that
// phrase_grace_defaults continues.
inline constexpr auto phrase_grace_defaults =
    "Numbered kinds default to and require the reciprocal of their number (1/4, 1/8, 1/16 or 1/32). "
    "The two unnumbered kinds default to 1/8 and accept any standard note value up to 1/4.";
inline constexpr auto phrase_grammar =
    "Space-separated content string. Pitches Eb4 F#5 C###4, drums d36 (0-127), rest r, chord [C4 E4 G4]. "
    "Tie out C4~ or [C4~ E4], tie in ~C4 or [~C4 E4]. Note attributes (ghost) (dead) (head=name). "
    "Durations :w :h :q (default) :e :s :32 :64 with up to two dots (:h..), or :3/8 (binary denominator <=1024). "
    "| checks a bar boundary. @1/4 seeks forward in the bar. Tuplets 3:2(A4:e G4:e F4:e) may nest. "
    "Append (elapsed=1/4) to check duration. Graces before a chord acciac(D5) appog(E5) grace4(F5) grace16(G5) grace32(A5), "
    "after it after8(D5) after16(E5) after32(F5). Use one pitch or chord and an optional duration suffix.";

Json declared_tools();

enum struct HandlerId {
    OPEN,
    CREATE,
    CLOSE,
    OUTLINE,
    QUERY,
    LAYOUT,
    READ_MUSIC,
    EDIT,
    EXPORT,
    RUNTIME_INFO,
    CHECKPOINT,
    RESTORE_CHECKPOINT,
    DROP_CHECKPOINT,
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

// One operation's published object schema, with the $defs it refers to.
Json op_schema(const OpSpec &spec);

// The schema table (declared_tools) and the handler table are written separately;
// returns an error unless they name the same tools exactly once.
[[nodiscard]] loia::Expected<void, loia::StrView> validate_registry() noexcept;

} // namespace music::api
