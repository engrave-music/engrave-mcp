// The add_marking wire object lowered to the engine's typed AddMark: shorthand types are expanded, each type
// takes only its own fields, and the fields become the mark's body.

module engrave_mcp.decode_internal;

import engrave;
import engrave_mcp.host;
import engrave_mcp.json;
import engrave_mcp.types;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.text;

namespace music::api::detail {
namespace {

using loia::StrView;
using Wire = AddMarkingWire;

loia::Unexpected<HostError> invalid(loia::String message) { return loia::Unexpected(invalid_error(loia::move(message))); }

// A dynamic, a hairpin subtype, a text kind or an articulation alias given as the type names the whole marking.
Result<void> expand(Wire &mark) {
    const auto implied = [&](StrView field) { return invalid(loia::format("'{}' already implies '{}'", mark.type, field)); };
    const auto shorthand = [&](loia::Optional<loia::String> &field, StrView name, StrView kind) -> Result<void> {
        if (field) return implied(name);
        field = loia::move(mark.type);
        mark.type = kind;
        return {};
    };
    const StrView type = mark.type;
    if (engrave::mark_token("dynamic", "value", type)) return shorthand(mark.value, "value", "dynamic");
    if (engrave::mark_token("hairpin", "subtype", type)) return shorthand(mark.subtype, "subtype", "hairpin");
    if (engrave::parse_text_kind(type)) return shorthand(mark.kind, "kind", "text");
    if (type == "trill" && !mark.anchor) return {}; // The line, unless it is anchored like an ornament.
    if (engrave::mark_token("articulation", "symbol", type)) return shorthand(mark.symbol, "symbol", "articulation");
    if (engrave::mark_token("ornament", "symbol", type)) return shorthand(mark.symbol, "symbol", "ornament");
    return {};
}

// The element a line type creates, by its token or its element name; empty for a point marking.
StrView line_element(StrView type) {
    for (const auto &kind : engrave::mark_vocabulary()) {
        if (kind.line && !kind.element.empty() && (type == kind.kind || type == kind.element)) return kind.element;
    }
    return {};
}

Result<void> check_fields(const Wire &mark, StrView line, bool paired) {
    const StrView type = mark.type;
    const bool endpoints = !line.empty() || paired;
    const bool clef = type == "clef";
    const bool lyric = type == "lyric";
    const bool articulation = type == "articulation" || type == "ornament";
    const bool subtype = clef || type == "arpeggio" || type == "tremolo" || type == "barline" || line == "HairPin" || line == "Ottava" ||
                         line == "Trill" || line == "Glissando";
    const bool text =
        type == "dynamic" || type == "text" || type == "harmony" || type == "tempo" || lyric || line == "Glissando" || line == "TextLine";

    struct Field {
        StrView name;
        bool present;
        bool allowed;
    };

    const Field fields[] = {{"anchor", mark.anchor.has_value(), !endpoints},
                            {"start", mark.start.has_value(), endpoints},
                            {"end", mark.end.has_value(), endpoints},
                            {"value", mark.value.has_value(), type == "dynamic" || clef},
                            {"symbol", mark.symbol.has_value(), articulation || type == "fermata"},
                            {"ornament", mark.ornament.has_value(), articulation},
                            {"kind", mark.kind.has_value(), type == "text"},
                            {"scope", mark.scope.has_value(),
                             type == "dynamic" || line == "HairPin" || (type == "text" && mark.kind && *mark.kind == "expression")},
                            {"subtype", mark.subtype.has_value(), subtype},
                            {"text", mark.text.has_value(), text},
                            {"rich", mark.rich, text},
                            {"clef", mark.clef.has_value(), clef},
                            {"verse", mark.verse.has_value(), lyric},
                            {"syllabic", mark.syllabic.has_value(), lyric},
                            {"melisma", mark.melisma.has_value(), lyric}};
    for (const auto &field : fields) {
        if (!field.present || field.allowed) continue;
        if (field.name == "value" && subtype) return invalid(loia::format("{} uses 'subtype', not 'value'", type));
        if (field.name == "anchor") return invalid(loia::format("{} uses 'start' and 'end', not 'anchor'", type));
        if (field.name == "start" || field.name == "end") return invalid(loia::format("{} uses 'anchor', not '{}'", type, field.name));
        return invalid(loia::format("unexpected field '{}' for {}", field.name, type));
    }
    if (type == "ornament" && !mark.ornament.value_or(true)) return invalid("ornament cannot set 'ornament' to false");
    if (clef && int(mark.clef.has_value()) + int(mark.value.has_value()) + int(mark.subtype.has_value()) != 1) {
        return invalid("clef requires exactly one of 'clef', 'value' or 'subtype'");
    }
    if (endpoints && (!mark.start || !mark.end)) return invalid(loia::format("{} requires start and end", type));
    if (!endpoints && !mark.anchor) return invalid(loia::format("{} requires anchor", type));
    return {};
}

// A tempo marking is the tempo text style at a position.
Result<engrave::Op> tempo(Wire &mark) {
    if (!mark.text || mark.text->empty()) return invalid("tempo needs text");
    if (!mark.props.empty()) return invalid("tempo takes no props; set them on the created element");
    engrave::AddText text{.style = "tempo", .text = loia::move(*mark.text), .rich = mark.rich};
    if (const auto *address = loia::get_if<engrave::Address>(&*mark.anchor)) {
        text.at = *address;
    } else if (const auto *at = loia::get_if<engrave::ElementAt>(&*mark.anchor);
               at && !at->note_index && !at->pitch && !at->type && !at->index) {
        text.at = at->at;
    } else {
        return invalid("anchor: tempo takes a position or a segment address");
    }
    return engrave::Op{loia::move(text)};
}

loia::String take(loia::Optional<loia::String> &field) { return field ? loia::move(*field) : loia::String{}; }

Result<engrave::MarkBody> body(Wire &mark, StrView line, bool paired) {
    using namespace engrave;
    const StrView type = mark.type;
    if (line == "Slur") return MarkBody{SlurMark{}};
    if (line == "HairPin") return MarkBody{HairpinMark{take(mark.subtype)}};
    if (line == "Glissando") return MarkBody{GlissandoMark{take(mark.subtype), loia::move(mark.text)}};
    if (line == "Trill") return MarkBody{TrillMark{take(mark.subtype)}};
    if (line == "Ottava") return MarkBody{OttavaMark{take(mark.subtype)}};
    if (line == "Pedal") return MarkBody{PedalMark{}};
    if (line == "TextLine") return MarkBody{TextLineMark{.begin_text = loia::move(mark.text)}};
    if (type == "dynamic") return MarkBody{DynamicMark{take(mark.value), loia::move(mark.text)}};
    if (type == "fermata") return MarkBody{FermataMark{take(mark.symbol)}};
    if (type == "articulation" || type == "ornament") {
        return MarkBody{ArticulationMark{take(mark.symbol), type == "ornament" || mark.ornament.value_or(false)}};
    }
    if (type == "text" || type == "harmony") {
        if (!mark.text || mark.text->empty()) return invalid("text is required");
        if (type == "harmony") return MarkBody{HarmonyMark{loia::move(*mark.text)}};
        const auto kind = parse_text_kind(mark.kind ? mark.kind->view() : StrView("staff_text"));
        if (!kind) return invalid("unknown text kind");
        return MarkBody{TextMark{*kind, loia::move(*mark.text)}};
    }
    if (type == "lyric") {
        if (!mark.text) return invalid("lyric needs text");
        return MarkBody{LyricMark{mark.verse, loia::move(*mark.text), take(mark.syllabic), mark.melisma}};
    }
    if (type == "arpeggio") return MarkBody{ArpeggioMark{take(mark.subtype)}};
    if (type == "tremolo") return MarkBody{TremoloMark{take(mark.subtype), paired}};
    if (type == "clef") return MarkBody{ClefMark{take(mark.clef ? mark.clef : mark.value ? mark.value : mark.subtype)}};
    if (type == "barline") return MarkBody{BarlineMark{take(mark.subtype)}};
    return invalid(loia::format("unknown marking type '{}'", type));
}

Result<engrave::Op> lower(Wire mark) {
    if (auto expanded = expand(mark); !expanded) return loia::Unexpected(loia::move(expanded.error()));
    const auto line = line_element(mark.type);
    bool paired = false;
    if (mark.type == "tremolo") {
        if (!mark.subtype) return invalid("tremolo needs a subtype");
        if (!engrave::mark_token("tremolo", "subtype", *mark.subtype)) return invalid("unknown tremolo subtype");
        paired = mark.subtype->starts_with('c');
    }
    if (auto checked = check_fields(mark, line, paired); !checked) return loia::Unexpected(loia::move(checked.error()));
    engrave::AddMark op{.rich = mark.rich};
    if (mark.scope) {
        if (*mark.scope == "instrument") {
            op.mark.scope = engrave::MarkScope::INSTRUMENT;
        } else if (*mark.scope == "staff") {
            op.mark.scope = engrave::MarkScope::STAFF;
        } else if (*mark.scope == "voice") {
            op.mark.scope = engrave::MarkScope::VOICE;
        } else {
            return invalid("scope must be instrument, staff or voice");
        }
    }
    if (mark.type == "tempo") return tempo(mark);
    auto made = body(mark, line, paired);
    if (!made) return loia::Unexpected(loia::move(made.error()));
    op.mark.body = loia::move(*made);
    op.start = mark.anchor ? loia::move(mark.anchor) : loia::move(mark.start);
    op.end = loia::move(mark.end);
    op.props = loia::move(mark.props);
    return engrave::Op{loia::move(op)};
}

} // namespace

Result<engrave::Op> decode_marking(loia::JsonRef j, const EditDecodeContext &ctx, bool tagged) {
    auto wire = decode_op_fields<AddMarkingWire>(j, ctx, tagged);
    if (!wire) return loia::Unexpected(loia::move(wire.error()));
    auto op = lower(loia::move(*wire));
    // A marking outside a batch has no operation index to place it, so its path does.
    if (!op && !tagged) op.error().message = loia::format("{}: {}", ctx.path, op.error().message);
    return op;
}

} // namespace music::api::detail
