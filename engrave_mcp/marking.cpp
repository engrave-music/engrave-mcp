// add_mark: the engine's typed Mark, discriminated on type. engrave::mark_vocabulary() names each kind's fields;
// the engine checks their tokens and anchors.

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

// The fields of every kind, filled from the request; each kind reads the ones its vocabulary lists.
struct MarkFields {
    loia::Optional<loia::String> value, custom_text, subtype, kind, text, symbol, syllabic, clef, direction;
    loia::Optional<loia::String> begin_text, continue_text, end_text, begin_hook, end_hook;
    bool niente = false;
    loia::Optional<i32> verse;
    loia::Optional<engrave::Fraction> melisma;

    loia::Optional<loia::String> *text_field(StrView name) {
        struct Entry {
            StrView name;
            loia::Optional<loia::String> MarkFields::*field;
        };

        static constexpr Entry entries[] = {
            {"value", &MarkFields::value},
            {"custom_text", &MarkFields::custom_text},
            {"subtype", &MarkFields::subtype},
            {"kind", &MarkFields::kind},
            {"text", &MarkFields::text},
            {"symbol", &MarkFields::symbol},
            {"syllabic", &MarkFields::syllabic},
            {"clef", &MarkFields::clef},
            {"direction", &MarkFields::direction},
            {"begin_text", &MarkFields::begin_text},
            {"continue_text", &MarkFields::continue_text},
            {"end_text", &MarkFields::end_text},
            {"begin_hook", &MarkFields::begin_hook},
            {"end_hook", &MarkFields::end_hook},
        };
        for (const auto &entry : entries) {
            if (entry.name == name) return &(this->*entry.field);
        }
        return nullptr;
    }
};

loia::String take(loia::Optional<loia::String> &field) { return field ? loia::move(*field) : loia::String{}; }

Result<void> read_field(MarkFields &fields, const engrave::MarkFieldSpec &spec, loia::JsonRef value, StrView path) {
    using enum engrave::MarkFieldKind;
    switch (spec.kind) {
        case BOOL: {
            if (spec.name != "niente") break;
            const auto flag = value.try_bool();
            if (!flag.has_value()) return loia::Unexpected(field_error(path, "wrong type", "true or false"));
            fields.niente = *flag;
            return {};
        }
        case VERSE: {
            if (spec.name != "verse") break;
            auto verse = edit_integer(value, path, op_int_range(OpFieldKind::VERSE));
            if (!verse) return loia::Unexpected(loia::move(verse.error()));
            fields.verse = *verse - 1;
            return {};
        }
        case FRACTION: {
            if (spec.name != "melisma_ticks") break;
            auto ticks = fraction(value, path);
            if (!ticks) return loia::Unexpected(loia::move(ticks.error()));
            fields.melisma = *ticks;
            return {};
        }
        case TEXT:
        case TOKEN:
        case SYMBOL:
        case DYNAMIC:
        case CLEF:
        case HOOK: {
            auto *slot = fields.text_field(spec.name);
            if (!slot) break;
            auto text = edit_text(value, path, OpFieldKind::XML_LONG_TEXT);
            if (!text) return loia::Unexpected(loia::move(text.error()));
            if (!spec.tokens.empty()) {
                for (const auto &[alias, token] : mark_aliases(spec)) {
                    if (*text == alias) {
                        *text = loia::String(token);
                        break;
                    }
                }
            }
            *slot = loia::move(*text);
            return {};
        }
    }
    return loia::Unexpected(field_error(path, "unsupported mark field", "a field this host writes"));
}

Result<engrave::MarkBody> body(StrView kind, MarkFields &f, StrView path) {
    using namespace engrave;
    if (kind == "dynamic") {
        if (!f.value && f.custom_text) f.value = "other-dynamics";
        if (!f.value || dynamic_fragment(*f.value) || !mark_token(kind, "value", *f.value) ||
            (*f.value == "other-dynamics" && (!f.custom_text || f.custom_text->empty()))) {
            return loia::Unexpected(field_error(edit_child(path, "value"), "invalid dynamic", "a listed value or custom_text"));
        }
        return MarkBody{DynamicMark{take(f.value), loia::move(f.custom_text)}};
    }
    if (kind == "hairpin") return MarkBody{HairpinMark{take(f.subtype), f.niente, loia::move(f.begin_text), loia::move(f.continue_text)}};
    if (kind == "text") {
        const auto text_kind = parse_text_kind(f.kind ? f.kind->view() : StrView("staff_text"));
        if (!text_kind) return loia::Unexpected(field_error(edit_child(path, "kind"), "invalid choice", "a listed text kind"));
        return MarkBody{TextMark{*text_kind, take(f.text)}};
    }
    if (kind == "articulation" || kind == "ornament") return MarkBody{ArticulationMark{take(f.symbol), kind == "ornament"}};
    if (kind == "fermata") return MarkBody{FermataMark{take(f.symbol)}};
    if (kind == "harmony") return MarkBody{HarmonyMark{take(f.text)}};
    if (kind == "lyric") return MarkBody{LyricMark{f.verse, take(f.text), take(f.syllabic), f.melisma}};
    if (kind == "arpeggio") return MarkBody{ArpeggioMark{take(f.subtype)}};
    if (kind == "tremolo") {
        if (!f.subtype) return loia::Unexpected(field_error(edit_child(path, "subtype"), "missing field", "a tremolo subtype"));
        const bool two_chord = two_chord_tremolo(*f.subtype);
        return MarkBody{TremoloMark{take(f.subtype), two_chord}};
    }
    if (kind == "clef") return MarkBody{ClefMark{take(f.clef)}};
    if (kind == "barline") return MarkBody{BarlineMark{take(f.subtype)}};
    if (kind == "slur") return MarkBody{SlurMark{loia::move(f.direction)}};
    if (kind == "glissando") return MarkBody{GlissandoMark{take(f.subtype), loia::move(f.text)}};
    if (kind == "trill") return MarkBody{TrillMark{take(f.subtype)}};
    if (kind == "ottava") {
        return MarkBody{OttavaMark{take(f.subtype), loia::move(f.begin_text), loia::move(f.continue_text), loia::move(f.end_text)}};
    }
    if (kind == "pedal") {
        return MarkBody{PedalMark{loia::move(f.begin_text), loia::move(f.continue_text), loia::move(f.end_text), loia::move(f.begin_hook),
                                  loia::move(f.end_hook)}};
    }
    if (kind == "text_line") {
        return MarkBody{TextLineMark{loia::move(f.begin_text), loia::move(f.continue_text), loia::move(f.end_text),
                                     loia::move(f.begin_hook), loia::move(f.end_hook)}};
    }
    return loia::Unexpected(field_error(edit_child(path, "type"), "unsupported mark type", "a kind this host writes"));
}

const engrave::MarkKindSpec *writable_kind(StrView name) {
    for (const auto &spec : engrave::mark_vocabulary()) {
        if (is_published_mark_kind(spec) && spec.kind == name) return &spec;
    }
    return nullptr;
}

} // namespace

Result<engrave::Op> decode_mark(loia::JsonRef j, const EditDecodeContext &ctx) {
    const auto type_path = edit_child(ctx.path, "type");
    const auto type = j["type"].try_str();
    if (!type) return loia::Unexpected(field_error(type_path, "missing mark type", "a mark_vocabulary kind"));
    if (*type == "lyric") return loia::Unexpected(field_error(type_path, "use add_lyrics", "a score_edit add_lyrics op"));
    const auto *kind = writable_kind(*type);
    if (!kind) return loia::Unexpected(field_error(type_path, "unknown mark type", "a writable mark_vocabulary kind"));
    engrave::AddMark op;
    MarkFields fields;
    bool has_at = false, has_start = false;
    for (const auto &[key, value] : j.members()) {
        const StrView name = key.view();
        if (name == "op" || name == "type") continue;
        const auto path = edit_child(ctx.path, name);
        const auto *spec = mark_field(*kind, name);
        if (!spec && !mark_takes_common(*kind, name)) {
            return loia::Unexpected(field_error(path, loia::format("{} takes no such field", kind->kind), "a mark_vocabulary field"));
        }
        const loia::JsonRef field(value);
        if (field.is_null()) continue;
        if (spec) {
            auto read = read_field(fields, *spec, field, path);
            if (!read) return loia::Unexpected(loia::move(read.error()));
        } else if (name == "set") {
            auto props = inline_props(field, path, ctx.batch.catalogue);
            if (!props) return loia::Unexpected(loia::move(props.error()));
            op.props = loia::move(*props);
        } else if (name == "at" || name == "start" || name == "end") {
            if (name == "at") has_at = true;
            if (name == "start") has_start = true;
            auto ref = edit_ref_operand(
                field, name == "end" || kind->kind == "barline" ? OpFieldKind::ANCHOR_OR_MEASURE : OpFieldKind::ANCHOR, path, ctx.op_index);
            if (!ref) return loia::Unexpected(loia::move(ref.error()));
            (name == "end" ? op.end : op.start) = loia::move(*ref);
        } else if (name == "scope") {
            const auto scope = field.try_str();
            const auto parsed = scope ? json_enum_find<engrave::MarkScope>(*scope) : loia::nullopt;
            if (!parsed || *parsed == engrave::MarkScope::SYSTEM) {
                return loia::Unexpected(field_error(path, "invalid choice", "instrument, staff or voice"));
            }
            op.mark.scope = *parsed;
        } else if (name == "rich") {
            const auto rich = field.try_bool();
            if (!rich.has_value()) return loia::Unexpected(field_error(path, "wrong type", "true or false"));
            op.rich = *rich;
        } else if (name == "stack") {
            const auto stack = field.try_bool();
            if (!stack.has_value()) return loia::Unexpected(field_error(path, "wrong type", "true or false"));
            op.stack = *stack;
        }
    }
    // Both at and start map to op.start. Check their spelling once the tremolo subtype is known.
    if (has_at && (has_start || op.end)) {
        return loia::Unexpected(field_error(edit_child(ctx.path, "at"), "conflicting position", "at alone or start and end"));
    }
    if (kind->anchor_mode == engrave::MarkAnchorMode::LINE ||
        (kind->anchor_mode == engrave::MarkAnchorMode::TREMOLO && fields.subtype && two_chord_tremolo(*fields.subtype))) {
        if (!has_start) return loia::Unexpected(field_error(edit_child(ctx.path, "start"), "missing position", "a start anchor"));
        if (!op.end) return loia::Unexpected(field_error(edit_child(ctx.path, "end"), "missing position", "an end anchor"));
    } else if (!has_at) {
        return loia::Unexpected(field_error(edit_child(ctx.path, "at"), "missing position", "a point anchor"));
    }
    auto made = body(kind->kind, fields, ctx.path);
    if (!made) return loia::Unexpected(loia::move(made.error()));
    op.mark.body = loia::move(*made);
    return engrave::Op{loia::move(op)};
}

} // namespace music::api::detail
