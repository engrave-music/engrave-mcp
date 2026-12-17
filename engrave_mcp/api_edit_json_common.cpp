module engrave_mcp.decode_internal;

import engrave;
import engrave_mcp.host;
import engrave_mcp.json;
import engrave_mcp.types;
import loia.core;
import loia.json;
import loia.reflect;
import loia.text;

namespace music::api::detail {

using loia::JsonRef;
using loia::StrView;

namespace {

// A bare number is a 1-based bar, staff or part that the engine resolves when the operation runs.
template <class Index>
Result<engrave::Ref> number(JsonRef j, StrView path) {
    auto n = edit_integer(j, path, {1, max_i32});
    if (!n) return loia::Unexpected(loia::move(n.error()));
    return engrave::Ref{Index{*n - 1}};
}

template <class Index>
Result<engrave::Ref> ordinal(JsonRef j, StrView path, usize op_index) {
    if (j.is_number()) return number<Index>(j, path);
    if constexpr (loia::SameAs<Index, engrave::MeasureIndex>) {
        if (j.is_object() && j.contains("bar") && !j.contains("kind") && !j.contains("from_op")) {
            for (const auto &[key, _] : j.members()) {
                if (key.view() != "bar") {
                    return loia::Unexpected(field_error(edit_child(path, key.view()), "unknown field", "bar"));
                }
            }
            auto bar = edit_integer(j["bar"], edit_child(path, "bar"), {0, max_i32});
            if (!bar) return loia::Unexpected(loia::move(bar.error()));
            return engrave::Ref{engrave::MeasureIndex{*bar, true}};
        }
    }
    if (j.is_object() && j.contains("kind")) {
        return loia::Unexpected(field_error(path, "address not accepted", "a 1-based number, EID or {from_op,item}"));
    }
    return edit_ref(j, path, op_index);
}

// An object is a segment address when it has "kind", an earlier op's item when it has "from_op", and otherwise a
// compact selector, which the engine resolves against the live score when the operation runs.
Result<engrave::Ref> selector(JsonRef j, StrView path, usize op_index) {
    if (j.is_object() && !j.contains("kind") && !j.contains("from_op")) {
        auto wire = decode_as<ElementAtWire>(j, path);
        if (!wire) return loia::Unexpected(loia::move(wire.error()));
        auto ref = selector_from_wire(loia::move(*wire));
        if (!ref) return loia::Unexpected(field_error(edit_child(path, "pitch"), ref.error().reason, ref.error().expected));
        return loia::move(*ref);
    }
    return edit_ref(j, path, op_index);
}

loia::Unexpected<HostError> token_error(StrView path, const TokenError &error) {
    return loia::Unexpected(field_error(path, error.reason, error.expected));
}

} // namespace

loia::String edit_child(StrView path, StrView key) { return loia::format("{}.{}", path, key); }

loia::String edit_element(StrView path, usize i) { return loia::format("{}[{}]", path, i); }

Result<i32> edit_integer(JsonRef j, StrView path, loia::Pair<i32, i32> range) {
    const auto value = j.try_int<i32>();
    if (!value || *value < range.first || *value > range.second) {
        return loia::Unexpected(invalid_error(loia::format("{}: invalid integer; expected {}..{}", path, range.first, range.second)));
    }
    return *value;
}

// Edit operands accept only segment addresses: the engine refuses to edit layout.
Result<engrave::SegmentAddress> edit_segment(JsonRef j, StrView path) {
    if (j["kind"].try_str() != loia::Optional<StrView>("segment")) {
        return loia::Unexpected(field_error(edit_child(path, "kind"), "address not editable", "segment"));
    }
    auto wire = decode_as<SegmentAddressWire>(j, path);
    if (!wire) return loia::Unexpected(loia::move(wire.error()));
    return segment_from_wire(loia::move(*wire));
}

Result<engrave::Pitch> edit_pitch(JsonRef j, StrView path) {
    if (j.is_number()) {
        auto midi = edit_integer(j, path, op_int_range(OpFieldKind::PITCH));
        if (!midi) return loia::Unexpected(loia::move(midi.error()));
        return engrave::Pitch{*midi};
    }
    const auto token = j.try_str();
    if (!token) return loia::Unexpected(field_error(path, "wrong type", "a MIDI number from 0 to 127 or a spelled pitch such as Eb4"));
    auto spelled = engrave::parse_spelled_pitch(*token);
    if (!spelled) return token_error(path, spelled.error());
    return engrave::Pitch{.spelled = *spelled};
}

Result<engrave::PitchDomain> edit_pitch_mode(JsonRef j, StrView path) {
    const auto token = j.try_str();
    const auto mode = token ? json_enum_find<engrave::PitchDomain>(*token) : loia::nullopt;
    if (!mode) return loia::Unexpected(field_error(path, "invalid choice", "concert or written"));
    return *mode;
}

Result<engrave::Ref> edit_ref(JsonRef j, StrView path, usize op_index) {
    if (j.is_string()) {
        auto id = decode_as<engrave::ElementId>(j, path);
        if (!id) return loia::Unexpected(loia::move(id.error()));
        return engrave::Ref{*id};
    }
    if (j.is_object() && j.contains("kind")) {
        auto address = edit_segment(j, path);
        if (!address) return loia::Unexpected(loia::move(address.error()));
        return engrave::Ref{engrave::Address{loia::move(*address)}};
    }
    auto wire = decode_as<OpRefWire>(j, path);
    if (!wire) return loia::Unexpected(loia::move(wire.error()));
    const auto op = static_cast<usize>(wire->from_op);
    if (op >= op_index) {
        return loia::Unexpected(
            invalid_error(loia::format("{}: OpRef must refer to an earlier operation; expected an EID or earlier op", path)));
    }
    return engrave::Ref{engrave::OpRef{op, static_cast<usize>(wire->item)}};
}

Result<engrave::Ref> edit_ref_operand(JsonRef j, OpFieldKind kind, StrView path, usize op_index) {
    switch (kind) {
        case OpFieldKind::MEASURE_REF: return ordinal<engrave::MeasureIndex>(j, path, op_index);
        case OpFieldKind::STAFF_REF: return ordinal<engrave::StaffIndex>(j, path, op_index);
        // A part keeps the plain reference forms, so an address reports its own kind.
        case OpFieldKind::PART_REF:
        case OpFieldKind::PART_REF_LIST: return j.is_number() ? number<engrave::PartIndex>(j, path) : edit_ref(j, path, op_index);
        case OpFieldKind::ANCHOR_OR_MEASURE: return j.is_number() ? number<engrave::MeasureIndex>(j, path) : selector(j, path, op_index);
        case OpFieldKind::DOM_TARGET: {
            if (!j.is_object() || !j.contains("owner")) return selector(j, path, op_index);
            auto wire = decode_as<AuthoredTargetWire>(j, path);
            if (!wire) return loia::Unexpected(loia::move(wire.error()));
            return engrave::Ref{authored_from_wire(loia::move(*wire))};
        }
        // The engine decides which selector keys each operand admits.
        case OpFieldKind::EDIT_REF:
        case OpFieldKind::NOTE_REF:
        case OpFieldKind::CHORD_REF:
        case OpFieldKind::ANCHOR: return selector(j, path, op_index);
        default: return edit_ref(j, path, op_index);
    }
}

Result<loia::String> edit_text(JsonRef j, StrView path, OpFieldKind kind) {
    if (kind != OpFieldKind::XML_LONG_TEXT) {
        auto wire = decode_as<WireText<text_max_chars>>(j, path);
        if (!wire) return loia::Unexpected(loia::move(wire.error()));
        return loia::move(wire->value);
    }
    auto wire = decode_as<WireText<long_text_max_chars>>(j, path);
    if (!wire) return loia::Unexpected(loia::move(wire.error()));
    if (!validate_xml_text(wire->value)) {
        return loia::Unexpected(invalid_error(loia::format("{}: invalid XML character; expected XML 1.0 text", path)));
    }
    return loia::move(wire->value);
}

// `object[descriptor]` names a catalogue entry whose kind types `object["value"]`.
Result<engrave::Value> edit_property_value(JsonRef object, StrView descriptor, StrView at, const ValueCatalogue &catalogue) {
    const auto key = object[descriptor].try_str();
    const auto val = object["value"];
    if (descriptor != "style" && key) {
        if (*key == "verse") {
            if (val.is_null()) return engrave::Value{loia::Monostate{}};
            if (const auto n = val.try_int<i64>(); n && *n >= 1 && *n <= 64) {
                return engrave::Value{*n - 1};
            }
            return loia::Unexpected(invalid_error(loia::format("{}.value: invalid verse; expected integer 1..64 (1-based)", at)));
        }
        if (*key == "syllabic") {
            if (val.is_null()) return engrave::Value{loia::Monostate{}};
            if (const auto s = val.try_str()) {
                if (*s == "single") return engrave::Value{i64{0}};
                if (*s == "begin") return engrave::Value{i64{1}};
                if (*s == "end") return engrave::Value{i64{2}};
                if (*s == "middle") return engrave::Value{i64{3}};
                return loia::Unexpected(invalid_error(loia::format(
                    "{}.value: invalid syllabic '{}'; expected \"single\", \"begin\", \"middle\", \"end\" or integer 0..3", at, *s)));
            }
            if (const auto n = val.try_int<i64>(); n && *n >= 0 && *n <= 3) {
                return engrave::Value{*n};
            }
            return loia::Unexpected(invalid_error(
                loia::format("{}.value: invalid syllabic; expected \"single\", \"begin\", \"middle\", \"end\" or integer 0..3", at)));
        }
    }
    const auto &table = descriptor == "style" ? catalogue.styles : catalogue.properties;
    const auto found = key ? table.find(*key) : table.end();
    if (found == table.end()) {
        return loia::Unexpected(invalid_error(loia::format("{}.{}: unknown descriptor; expected a catalogue entry", at, descriptor)));
    }
    return value(val, found->second, loia::format("{}.value", at));
}

Result<engrave::LockMeasureRange> edit_measure_group(JsonRef j, StrView path, usize op_index) {
    if (!j.is_object() || !j.contains("first") || !j.contains("last")) {
        return loia::Unexpected(field_error(path, "invalid group", "{first, last}"));
    }
    for (const auto &[key, value] : j.members()) {
        if (key.view() != "first" && key.view() != "last") {
            return loia::Unexpected(field_error(edit_child(path, key.view()), "unknown field", "first or last"));
        }
    }
    auto first = ordinal<engrave::MeasureIndex>(j["first"], edit_child(path, "first"), op_index);
    if (!first) return loia::Unexpected(loia::move(first.error()));
    auto last = ordinal<engrave::MeasureIndex>(j["last"], edit_child(path, "last"), op_index);
    if (!last) return loia::Unexpected(loia::move(last.error()));
    return engrave::LockMeasureRange{loia::move(*first), loia::move(*last)};
}

loia::StrView duplicate_mark(StrView type) {
    if (type == "Tremolo" || type == "TremoloSingleChord" || type == "TremoloTwoChord") return "tremolo";
    for (const auto &mark : engrave::mark_vocabulary()) {
        if (mark.writable && !mark.element.empty() && mark.element == type) return mark.kind;
    }
    return {};
}

Result<InlineProps> inline_props(JsonRef object, StrView path, const ValueCatalogue &catalogue) {
    if (!object.is_object()) return loia::Unexpected(field_error(path, "wrong type", "a property object"));
    InlineProps props;
    for (const auto &[name, raw] : object.members()) {
        const auto key = name.view();
        const auto at = edit_child(path, key);
        if (key != "placement" && key != "offset" && key != "color" && key != "visible") {
            return loia::Unexpected(field_error(at, "unsupported styling", "placement, offset, color or visible"));
        }
        if (raw.is_null()) continue;
        const auto found = catalogue.properties.find(key);
        if (found == catalogue.properties.end()) return loia::Unexpected(invalid_error(loia::format("{}: unknown property", at)));
        auto decoded = value(JsonRef(raw), found->second, at);
        if (!decoded) return loia::Unexpected(loia::move(decoded.error()));
        props.emplace_back(loia::String(key), loia::move(*decoded));
    }
    return props;
}

Result<engrave::Op> decode_write_phrase(JsonRef j, const EditDecodeContext &ctx) {
    auto wire = decode_op_fields<WritePhraseWire>(j, ctx);
    if (!wire) return loia::Unexpected(loia::move(wire.error()));
    const auto score = ctx.batch.scope.value_or(engrave::ScoreSel{});
    auto phrase = decode_phrase(wire->lanes, edit_child(ctx.path, "lanes"), score, ctx.op_index);
    if (!phrase) return loia::Unexpected(loia::move(phrase.error()));
    engrave::WritePhrase op{loia::move(*phrase)};
    op.replace_tuplets = wire->replace_tuplets.value_or(false);
    return engrave::Op{loia::move(op)};
}

Result<engrave::Op> decode_set_mix(JsonRef j, const EditDecodeContext &ctx) {
    auto wire = decode_op_fields<SetMixWire>(j, ctx);
    if (!wire) return loia::Unexpected(loia::move(wire.error()));
    engrave::SetAudioMix op{.score = wire->excerpt, .reverb = wire->reverb, .reverb_send = wire->reverb_send};
    if (const auto &m = wire->master) op.master = engrave::MixPatch{m->volume_db, m->balance, m->mute, m->solo};
    const auto raw_tracks = j["tracks"].elements();
    for (usize i = 0; i < wire->tracks.size(); ++i) {
        const auto &t = wire->tracks[i];
        const auto path = edit_element(edit_child(ctx.path, "tracks"), i);
        auto part = ordinal<engrave::PartIndex>(JsonRef(t.part), edit_child(path, "part"), ctx.op_index);
        if (!part) return loia::Unexpected(loia::move(part.error()));
        loia::Optional<engrave::AssetRef> sf;
        if (t.soundfont.has_value()) {
            if (const auto *name = loia::get_if<loia::String>(&*t.soundfont)) {
                if (!valid_utf8(*name)) {
                    return loia::Unexpected(invalid_error(loia::format("{}.soundfont: path is not valid UTF-8", path)));
                }
                sf = engrave::AssetRef{*name};
            } else {
                sf = engrave::AssetRef{engrave::AssetId{loia::get<u64>(*t.soundfont)}};
            }
        } else if (i < raw_tracks.size() && raw_tracks[i].contains("soundfont") && raw_tracks[i]["soundfont"].is_null()) {
            sf = engrave::AssetRef{loia::String{}};
        }
        op.tracks.push_back(
            {.track = {.instrument_id = t.instrument_id.value_or(loia::String{}), .chord_symbols = t.chord_symbols.value_or(false)},
             .gain_db = t.volume_db,
             .pan = t.balance,
             .mute = t.mute,
             .solo = t.solo,
             .soundfont = loia::move(sf),
             .part = loia::move(*part)});
    }
    return engrave::Op{loia::move(op)};
}

} // namespace music::api::detail
