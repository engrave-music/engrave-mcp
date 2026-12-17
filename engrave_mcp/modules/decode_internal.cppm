export module engrave_mcp.decode_internal;

import engrave;
import engrave_mcp.host;
import engrave_mcp.json;
import engrave_mcp.types;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.json_meta;
import loia.reflect;
import loia.text;

export namespace music::api::detail {

[[nodiscard]] inline loia::Optional<engrave::ElementId> parse_eid(loia::StrView text) {
    auto id = engrave::element_id_from_string(text);
    if (!id || engrave::to_string(*id) != text) return loia::nullopt;
    return *id;
}

} // namespace music::api::detail

export namespace loia {

template <>
struct JsonCodec<engrave::ElementId> {
    static constexpr auto json_kind_mask = JsonKindMask::String;

    static inline bool read_dom(JsonRef ref, engrave::ElementId &out, JsonDecodeError &err) {
        const auto s = ref.try_str();
        const auto id = s ? music::api::detail::parse_eid(*s) : nullopt;
        if (!id) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail.assign("invalid element ID; expected a canonical EID");
            return false;
        }
        out = *id;
        return true;
    }

    static inline void write(JsonWriter &w, const engrave::ElementId &id) { w.write_string(engrave::to_string(id).view()); }

    static inline Json write_dom(const engrave::ElementId &id) { return Json(engrave::to_string(id)); }
};

// Strings name EIDs. Objects with "owner" name authored targets, those with "kind" addresses, and the rest compact selectors.
template <>
struct JsonCodec<music::api::detail::QueryTargetWire> {
    static constexpr auto json_kind_mask = JsonKindMask::String | JsonKindMask::Object;

    static inline bool read_dom(JsonRef ref, music::api::detail::QueryTargetWire &out, JsonDecodeError &err) {
        using namespace music::api::detail;
        if (ref.is_string()) {
            engrave::ElementId id;
            if (!JsonCodec<engrave::ElementId>::read_dom(ref, id, err)) return false;
            out.ref = id;
            return true;
        }
        if (!ref.is_object()) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail.assign("wrong type; expected an EID, selector or address");
            return false;
        }
        if (ref.contains("owner")) {
            auto authored = from_json_dom<AuthoredTargetWire>(ref);
            if (!authored) {
                err = loia::move(authored.error());
                return false;
            }
            out.ref = authored_from_wire(loia::move(*authored));
            return true;
        }
        if (ref.contains("kind")) {
            auto address = from_json_dom<AddressWire>(ref);
            if (!address) {
                err = loia::move(address.error());
                return false;
            }
            out.ref = address_from_wire(loia::move(*address));
            return true;
        }
        auto wire = from_json_dom<ElementAtWire>(ref);
        if (!wire) {
            err = loia::move(wire.error());
            return false;
        }
        auto selector = selector_from_wire(loia::move(*wire));
        if (!selector) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("pitch");
            err.detail = loia::format("{}; expected {}", selector.error().reason, selector.error().expected);
            return false;
        }
        out.ref = loia::move(*selector);
        return true;
    }
};

template <>
struct JsonCodec<engrave::Value> {
    static inline Json write_dom(const engrave::Value &v) { return music::api::encode(v); }
};

} // namespace loia

export namespace music::api::detail {

// Decodes through the type's reflection or JsonCodec; failures name `path` and the offending field.
template <class T>
Result<T> decode_as(loia::JsonRef j, loia::StrView path = {}) {
    auto parsed = loia::from_json_dom<T>(j);
    if (!parsed) return loia::Unexpected(decode_error(parsed.error(), path));
    return loia::move(*parsed);
}

inline Result<engrave::Fraction> fraction(loia::JsonRef j, loia::StrView path = {}) { return decode_as<engrave::Fraction>(j, path); }

// ---------------------------------------------------------------------------
// Shared edit-op decoding machinery (sharded across api_edit_json_{a,b}.cpp)
// ---------------------------------------------------------------------------

struct EditDecodeContext {
    usize op_index;
    loia::StrView path;
    const BatchContext &batch;
};

loia::String edit_child(loia::StrView path, loia::StrView key);
loia::String edit_element(loia::StrView path, usize i);
Result<i32> edit_integer(loia::JsonRef j, loia::StrView path, loia::Pair<i32, i32> range);
Result<engrave::SegmentAddress> edit_segment(loia::JsonRef j, loia::StrView path);
// A compact selector {measure, offset?, staff?, voice?, note?|pitch?, type?, index?} with 1-based ordinals.
// An EID, a segment address or {from_op,item}.
Result<engrave::Ref> edit_ref(loia::JsonRef j, loia::StrView path, usize op_index);
// A MIDI number or a spelled pitch such as Eb4.
Result<engrave::Pitch> edit_pitch(loia::JsonRef j, loia::StrView path);
Result<engrave::PitchDomain> edit_pitch_mode(loia::JsonRef j, loia::StrView path);
Result<engrave::Ref> edit_ref_operand(loia::JsonRef j, OpFieldKind kind, loia::StrView path, usize op_index);
Result<loia::String> edit_text(loia::JsonRef j, loia::StrView path, OpFieldKind kind);
Result<engrave::Value> edit_property_value(loia::JsonRef object, loia::StrView descriptor, loia::StrView at,
                                           const ValueCatalogue &catalogue);
using InlineProps = loia::Vec<loia::Pair<loia::String, engrave::Value>>;
Result<InlineProps> inline_props(loia::JsonRef object, loia::StrView path, const ValueCatalogue &catalogue);
loia::StrView duplicate_mark(loia::StrView type);
Result<engrave::LockMeasureRange> edit_measure_group(loia::JsonRef j, loia::StrView path, usize op_index);

template <class T, class Decode>
Result<loia::Vec<T>> edit_list(loia::JsonRef j, loia::StrView path, Decode &&decode) {
    if (!j.is_array()) return loia::Unexpected(field_error(path, "wrong type", "an array"));
    const auto elements = j.elements();
    loia::Vec<T> out;
    out.reserve(elements.size());
    for (usize i = 0; i < elements.size(); ++i) {
        auto decoded = decode(loia::JsonRef(elements[i]), edit_element(path, i).view());
        if (!decoded) return loia::Unexpected(loia::move(decoded.error()));
        out.push_back(loia::move(*decoded));
    }
    return out;
}

template <class T>
Result<void> decode_edit_field(loia::JsonRef op, loia::JsonRef value, const OpFieldSpec &spec, T &target, loia::StrView path,
                               const EditDecodeContext &ctx) {
    const auto assign = [&](auto decoded) -> Result<void> {
        if (!decoded) return loia::Unexpected(loia::move(decoded.error()));
        target = loia::move(*decoded);
        return {};
    };
    if constexpr (loia::SameAs<T, engrave::Ref> || loia::SameAs<T, loia::Optional<engrave::Ref>>) {
        if (spec.kind == OpFieldKind::BAR_INT) {
            auto bar = edit_integer(value, path, op_int_range(OpFieldKind::BAR_INT));
            if (!bar) return loia::Unexpected(loia::move(bar.error()));
            target = engrave::Ref{engrave::MeasureIndex{*bar, true}};
            return {};
        }
        return assign(edit_ref_operand(value, spec.kind, path, ctx.op_index));
    } else if constexpr (loia::SameAs<T, engrave::MeasureEnd>) {
        auto measure = edit_ref_operand(value, spec.kind, path, ctx.op_index);
        if (!measure) return loia::Unexpected(loia::move(measure.error()));
        target = engrave::MeasureEnd{loia::move(*measure)};
        return {};
    } else if constexpr (loia::SameAs<T, loia::Optional<engrave::ScoreSel>>) {
        auto excerpt = decode_as<engrave::ElementId>(value, path);
        if (!excerpt) return loia::Unexpected(loia::move(excerpt.error()));
        target = engrave::ScoreSel{*excerpt};
        return {};
    } else if constexpr (loia::SameAs<T, engrave::Fraction> || loia::SameAs<T, loia::Optional<engrave::Fraction>>) {
        return assign(decode_as<engrave::Fraction>(value, path));
    } else if constexpr (loia::SameAs<T, loia::String> || loia::SameAs<T, loia::Optional<loia::String>>) {
        return assign(edit_text(value, path, spec.kind));
    } else if constexpr (loia::SameAs<T, bool> || loia::SameAs<T, loia::Optional<bool>>) {
        const auto flag = value.try_bool();
        if (!flag.has_value()) return loia::Unexpected(field_error(path, "wrong type", "true or false"));
        target = *flag;
        return {};
    } else if constexpr (loia::SameAs<T, i32> || loia::SameAs<T, loia::Optional<i32>>) {
        if (spec.kind == OpFieldKind::KEY_SIG) {
            auto key = decode_as<WireKeySig>(value, path);
            if (!key) return loia::Unexpected(loia::move(key.error()));
            target = key->fifths;
            return {};
        }
        return assign(edit_integer(value, path, op_int_range(spec.kind)));
    } else if constexpr (loia::SameAs<T, u8> || loia::SameAs<T, loia::Optional<u8>>) {
        auto n = edit_integer(value, path, op_int_range(spec.kind));
        if (!n) return loia::Unexpected(loia::move(n.error()));
        target = static_cast<u8>(*n);
        return {};
    } else if constexpr (loia::SameAs<T, double> || loia::SameAs<T, loia::Optional<double>>) {
        const auto num = value.try_f64();
        const bool unit = spec.kind == OpFieldKind::UNIT_REAL;
        if (!num || !(unit ? *num >= 0.0 && *num <= 1.0 : *num > 0.0 && *num <= loia::max_value<double>())) {
            return loia::Unexpected(field_error(path, "invalid number", unit ? "a number from 0 to 1" : "a positive finite number"));
        }
        target = *num;
        return {};
    } else if constexpr (loia::SameAs<T, engrave::SetPitch>) {
        auto pitch = edit_pitch(value, path);
        if (!pitch) return loia::Unexpected(loia::move(pitch.error()));
        if (pitch->spelled && op.contains("tpc") && !op["tpc"].is_null()) {
            return loia::Unexpected(field_error(path, "conflicting spelling", "a MIDI number with tpc, or a spelled pitch without it"));
        }
        target.pitch = pitch->pitch;
        target.spelled = pitch->spelled;
        return {};
    } else if constexpr (loia::SameAs<T, engrave::PitchDomain>) {
        return assign(edit_pitch_mode(value, path));
    } else if constexpr (loia::SameAs<T, engrave::LockSystems::Mode>) {
        const auto token = value.try_str();
        const auto mode = token ? json_enum_find<engrave::LockSystems::Mode>(*token) : loia::nullopt;
        if (!mode) return loia::Unexpected(field_error(path, "invalid choice", "current_layout or explicit"));
        target = *mode;
        return {};
    } else if constexpr (loia::SameAs<T, loia::Vec<engrave::LockMeasureRange>>) {
        return assign(edit_list<engrave::LockMeasureRange>(
            value, path, [&](loia::JsonRef group, loia::StrView at) { return edit_measure_group(group, at, ctx.op_index); }));
    } else if constexpr (loia::SameAs<T, loia::Vec<engrave::Ref>>) {
        return assign(edit_list<engrave::Ref>(
            value, path, [&](loia::JsonRef part, loia::StrView at) { return edit_ref_operand(part, spec.kind, at, ctx.op_index); }));
    } else if constexpr (loia::SameAs<T, loia::Vec<i32>>) {
        return assign(
            edit_list<i32>(value, path, [&](loia::JsonRef n, loia::StrView at) { return edit_integer(n, at, op_int_range(spec.kind)); }));
    } else if constexpr (loia::SameAs<T, engrave::Value>) {
        return assign(edit_property_value(op, spec.kind == OpFieldKind::STYLE_VALUE ? "style" : "property", ctx.path, ctx.batch.catalogue));
    } else if constexpr (loia::SameAs<T, loia::Vec<loia::Pair<loia::String, engrave::Value>>>) {
        if (spec.kind == OpFieldKind::INLINE_PROPS) return assign(inline_props(value, path, ctx.batch.catalogue));
        using Prop = loia::Pair<loia::String, engrave::Value>;
        return assign(edit_list<Prop>(value, path, [&](loia::JsonRef prop, loia::StrView at) -> Result<Prop> {
            auto wire = decode_as<NamedPropWire>(prop, at);
            if (!wire) return loia::Unexpected(loia::move(wire.error()));
            auto decoded = edit_property_value(prop, "name", at, ctx.batch.catalogue);
            if (!decoded) return loia::Unexpected(loia::move(decoded.error()));
            if (wire->name == "verse") wire->name = "no";
            return Prop{loia::move(wire->name), loia::move(*decoded)};
        }));
    } else {
        // A wire struct with its own codec: phrase lanes, the master mix and mix tracks.
        return assign(decode_as<T>(value, path));
    }
}

template <auto Accessor, class OpT>
Result<void> decode_bound_field(loia::JsonRef op_json, loia::JsonRef value, const OpFieldBind<Accessor> &binding, OpT &op,
                                loia::StrView path, const EditDecodeContext &ctx) {
    if (!binding.spec.required && value.is_null()) return {};
    return decode_edit_field(op_json, value, binding.spec, access_op_member<Accessor>(op), path, ctx);
}

// Missing fields are reported first; then each member is decoded in key order, so the first
// unknown or invalid key names the error. A tagged object carries the "op" key that selected OpT.
template <class OpT>
Result<OpT> decode_op_fields(loia::JsonRef j, const EditDecodeContext &ctx, bool tagged = true) {
    for (const OpFieldSpec &field : op_fields_storage<OpT>) {
        if (field.required && !j.contains(field.name)) {
            return loia::Unexpected(field_error(edit_child(ctx.path, field.name), "missing field", "a value"));
        }
    }
    constexpr bool has_measure_or_bar = [] {
        bool has_m = false;
        bool has_b = false;
        for (const OpFieldSpec &field : op_fields_storage<OpT>) {
            if (field.name == "measure") has_m = true;
            if (field.name == "bar") has_b = true;
        }
        return has_m && has_b;
    }();
    if constexpr (has_measure_or_bar) {
        const bool got_measure = j.contains("measure") && !j["measure"].is_null();
        const bool got_bar = j.contains("bar") && !j["bar"].is_null();
        if (got_measure && got_bar) {
            return loia::Unexpected(field_error(edit_child(ctx.path, "bar"), "conflicting measure selectors", "either measure or bar"));
        }
        if constexpr (!loia::SameAs<OpT, engrave::SetPickup>) {
            if (!got_measure && !got_bar) {
                return loia::Unexpected(field_error(edit_child(ctx.path, "measure"), "missing field", "measure or bar"));
            }
        }
    }
    OpT op{};
    if constexpr (loia::SameAs<OpT, engrave::SetLayoutBreak>) op.on = true;
    for (const auto &[key, value] : j.members()) {
        const loia::StrView name = key.view();
        if (tagged && name == "op") continue;
        const auto path = edit_child(ctx.path, name);
        bool known = false;
        Result<void> status{};
        loia::apply(
            [&](const auto &...binding) {
                loia::ignore =
                    ((binding.spec.name == name &&
                      (known = true, status = decode_bound_field(j, loia::JsonRef(value), binding, op, path.view(), ctx), true)) ||
                     ...);
            },
            OpTraits<OpT>::bindings);
        if (!known) return loia::Unexpected(field_error(path, "unknown field", "a supported parameter"));
        if (!status) return loia::Unexpected(loia::move(status.error()));
    }
    return op;
}

// The operations a field table cannot describe: a typed mark, and phrase lanes and mix patches.
Result<engrave::Op> decode_mark(loia::JsonRef j, const EditDecodeContext &ctx);
Result<engrave::Op> decode_write_phrase(loia::JsonRef j, const EditDecodeContext &ctx);
Result<engrave::Op> decode_set_mix(loia::JsonRef j, const EditDecodeContext &ctx);

template <class OpT>
Result<engrave::Op> decode_typed_op(loia::JsonRef j, const EditDecodeContext &ctx) {
    if constexpr (loia::SameAs<OpT, engrave::AddMark>) {
        return decode_mark(j, ctx);
    } else if constexpr (loia::SameAs<OpT, engrave::WritePhrase>) {
        return decode_write_phrase(j, ctx);
    } else if constexpr (loia::SameAs<OpT, engrave::SetAudioMix>) {
        return decode_set_mix(j, ctx);
    } else {
        if constexpr (loia::SameAs<OpT, engrave::Add> || loia::SameAs<OpT, engrave::AddSpanner>) {
            const auto kind = duplicate_mark(j["type"].str_or());
            if (!kind.empty()) {
                return loia::Unexpected(invalid_error(kind == "lyric" ? loia::format("{}.type: use add_lyrics", ctx.path) :
                                                                        loia::format("{}.type: use add_mark {}", ctx.path, kind)));
            }
        }
        auto op = decode_op_fields<OpT>(j, ctx);
        if (!op) return loia::Unexpected(loia::move(op.error()));
        if constexpr (loia::SameAs<OpT, engrave::AddSpanner>) {
            if (loia::holds_alternative<engrave::MeasureIndex>(op->end)) {
                return engrave::Op{engrave::AddSpannerToBarEnd{loia::move(op->type), loia::move(op->start),
                                                               engrave::MeasureEnd{loia::move(op->end)}, loia::move(op->props)}};
            }
        }
        if constexpr (loia::SameAs<OpT, engrave::AddLyrics>) {
            if (op->verse) --*op->verse;
        }
        if constexpr (loia::SameAs<OpT, engrave::SetProperty> || loia::SameAs<OpT, engrave::ResetProperty>) {
            if (op->property == "verse") op->property = "no";
        }
        return engrave::Op{loia::move(*op)};
    }
}

// Decodes `name` when it is one of the Tuple's operations from Offset to Offset + sizeof...(I).
template <class Tuple, usize Offset, usize... I>
bool decode_op_range(loia::StrView name, loia::JsonRef j, const EditDecodeContext &ctx, Result<engrave::Op> &out, loia::IndexSeq<I...>) {
    return ((name == OpTraits<loia::tuple_element_t<Offset + I, Tuple>>::name &&
             (out = decode_typed_op<loia::tuple_element_t<Offset + I, Tuple>>(j, ctx), true)) ||
            ...);
}

} // namespace music::api::detail
