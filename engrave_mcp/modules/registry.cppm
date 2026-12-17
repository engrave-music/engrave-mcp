export module engrave_mcp.registry;

import engrave_mcp.json;
import loia.core;
import loia.text;

export namespace music::api {

// The phrase grammar a write_phrase lane's content follows.
inline constexpr auto phrase_grace_defaults = "Numbered graces use fixed value; acciac/appog default 1/8.";
inline constexpr auto phrase_grammar =
    "Space-separated tokens; span bars with |. Order: [grace] pitch/chord [attrs] [:dur] [~] [after-grace]. "
    "Pitches Eb4 F#5, chord [C4 E4 G4], rest r, drums d0..127 (GM: d36=kick d38=snare d42/46/44=hh d49=crash d51=ride). "
    "Ties ~C4 / C4~. Attrs (ghost)(dead)(head=name). Durs :w :h :q(default) :e :s :32 :64, dots :h.., or :3/8. "
    "@1/4 seeks in bar. Tuplets 3:2(A4:e G4:e F4:e). Graces: acciac/appog/grace4/16/32(...), after8/16/32(...).";

Json declared_tools();

enum struct HandlerId { OPEN, CREATE, READ, LAYOUT, EDIT, CHECKPOINT, EXPORT, CLOSE, RUNTIME, COUNT };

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

// Compact per-kind catalogue for add_mark, derived directly from engrave::mark_vocabulary().
Json mark_kinds_catalogue();

// The schema table (declared_tools) and the handler table are written separately;
// returns an error unless they name the same tools exactly once.
[[nodiscard]] loia::Expected<void, loia::StrView> validate_registry() noexcept;

} // namespace music::api
