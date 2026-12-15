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

// A string is an EID, an object with "kind" an address, and any other object a compact selector.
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

inline Result<engrave::ElementId> eid(loia::JsonRef j, loia::StrView path = {}) { return decode_as<engrave::ElementId>(j, path); }

inline Result<engrave::Fraction> fraction(loia::JsonRef j, loia::StrView path = {}) { return decode_as<engrave::Fraction>(j, path); }

// ---------------------------------------------------------------------------
// Shared edit-op decoding machinery (sharded across api_edit_json_{a,b}.cpp)
// ---------------------------------------------------------------------------

struct EditDecodeContext {
    usize index; // an OpRef may only name an operation before this one
    loia::StrView path;
    const ValueCatalogue &catalogue;
};

loia::String edit_child(loia::StrView path, loia::StrView key);
loia::String edit_element(loia::StrView path, usize i);
Result<i32> edit_integer(loia::JsonRef j, loia::StrView path, loia::Pair<i32, i32> range);
Result<engrave::SegmentAddress> edit_segment(loia::JsonRef j, loia::StrView path);
Result<engrave::RelativePosition> edit_relative(loia::JsonRef j, loia::StrView path);
// A compact selector {measure, offset?, staff?, voice?, note?|pitch?, type?, index?} with 1-based ordinals.
// An EID, a segment address or {from_op,item}.
Result<engrave::Ref> edit_ref(loia::JsonRef j, loia::StrView path, usize before);
// A MIDI number or a spelled pitch such as Eb4.
Result<engrave::Pitch> edit_pitch(loia::JsonRef j, loia::StrView path);
// A note to enter: a spelled pitch such as Eb4, or {pitch, tpc?}.
Result<engrave::Pitch> edit_entry_pitch(loia::JsonRef j, loia::StrView path);
// A MIDI number or a phrase drum key such as d36.
Result<engrave::DrumKey> edit_drum_key(loia::JsonRef j, loia::StrView path);
Result<engrave::PitchDomain> edit_pitch_mode(loia::JsonRef j, loia::StrView path);
Result<engrave::Ref> edit_ref_operand(loia::JsonRef j, OpFieldKind kind, loia::StrView path, usize before);
Result<loia::String> edit_text(loia::JsonRef j, loia::StrView path, OpFieldKind kind);
Result<engrave::Value> edit_property_value(loia::JsonRef object, loia::StrView descriptor, loia::StrView at,
                                           const ValueCatalogue &catalogue);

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

// EditAddress or EntryAddress: a compact position or a segment address.
template <class Position>
Result<Position> edit_position(loia::JsonRef j, loia::StrView path) {
    if (!j.is_object()) return loia::Unexpected(field_error(path, "wrong type", "a compact position or segment address"));
    if (!j.contains("kind")) {
        auto compact = edit_relative(j, path);
        if (!compact) return loia::Unexpected(loia::move(compact.error()));
        return Position{*compact};
    }
    auto address = edit_segment(j, path);
    if (!address) return loia::Unexpected(loia::move(address.error()));
    if constexpr (loia::SameAs<Position, engrave::EditAddress>) {
        return Position{engrave::Address{loia::move(*address)}};
    } else {
        return Position{loia::move(*address)};
    }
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
        return assign(edit_ref_operand(value, spec.kind, path, ctx.index));
    } else if constexpr (loia::SameAs<T, engrave::MeasureEnd>) {
        auto measure = edit_ref_operand(value, spec.kind, path, ctx.index);
        if (!measure) return loia::Unexpected(loia::move(measure.error()));
        target = engrave::MeasureEnd{loia::move(*measure)};
        return {};
    } else if constexpr (loia::SameAs<T, engrave::EditAddress> || loia::SameAs<T, engrave::EntryAddress>) {
        return assign(edit_position<T>(value, path));
    } else if constexpr (loia::SameAs<T, loia::Optional<engrave::ScoreSel>>) {
        auto excerpt = decode_as<engrave::ElementId>(value, path);
        if (!excerpt) return loia::Unexpected(loia::move(excerpt.error()));
        target = engrave::ScoreSel{*excerpt};
        return {};
    } else if constexpr (loia::SameAs<T, engrave::Fraction> || loia::SameAs<T, loia::Optional<engrave::Fraction>>) {
        return assign(decode_as<engrave::Fraction>(value, path));
    } else if constexpr (loia::SameAs<T, loia::String> || loia::SameAs<T, loia::Optional<loia::String>>) {
        return assign(edit_text(value, path, spec.kind));
    } else if constexpr (loia::SameAs<T, engrave::GraceKind>) {
        const auto token = value.try_str();
        const auto kind = token ? json_enum_find<engrave::GraceKind>(*token) : loia::nullopt;
        if (!kind) return loia::Unexpected(field_error(path, "invalid choice", "a listed grace kind"));
        target = *kind;
        return {};
    } else if constexpr (loia::SameAs<T, bool> || loia::SameAs<T, loia::Optional<bool>>) {
        const auto flag = value.try_bool();
        if (!flag.has_value()) return loia::Unexpected(field_error(path, "wrong type", "true or false"));
        target = *flag;
        return {};
    } else if constexpr (loia::SameAs<T, i32> || loia::SameAs<T, loia::Optional<i32>>) {
        auto n = edit_integer(value, path, op_int_range(spec.kind));
        if (!n) return loia::Unexpected(loia::move(n.error()));
        // A verse is numbered from 1 on the wire and from 0 in the engine.
        target = spec.kind == OpFieldKind::VERSE ? *n - 1 : *n;
        return {};
    } else if constexpr (loia::SameAs<T, u8> || loia::SameAs<T, loia::Optional<u8>>) {
        auto n = edit_integer(value, path, op_int_range(spec.kind));
        if (!n) return loia::Unexpected(loia::move(n.error()));
        target = static_cast<u8>(*n);
        return {};
    } else if constexpr (loia::SameAs<T, double> || loia::SameAs<T, loia::Optional<double>>) {
        const auto num = value.try_f64();
        const bool finite = num && *num >= -loia::max_value<double>() && *num <= loia::max_value<double>();
        if (!finite || (spec.kind == OpFieldKind::POSITIVE_REAL && *num <= 0.0)) {
            return loia::Unexpected(field_error(path, "invalid number",
                                                spec.kind == OpFieldKind::POSITIVE_REAL ? "a positive finite number" : "a finite number"));
        }
        target = *num;
        return {};
    } else if constexpr (loia::SameAs<T, engrave::SetPitch>) {
        auto pitch = edit_pitch(value, path);
        if (!pitch) return loia::Unexpected(loia::move(pitch.error()));
        if (pitch->spelled && op.contains("tpc")) {
            return loia::Unexpected(field_error(path, "conflicting spelling", "a MIDI number with tpc, or a spelled pitch without it"));
        }
        target.pitch = pitch->pitch;
        target.spelled = pitch->spelled;
        return {};
    } else if constexpr (loia::SameAs<T, engrave::PitchDomain>) {
        return assign(edit_pitch_mode(value, path));
    } else if constexpr (loia::SameAs<T, loia::Vec<engrave::Pitch>>) {
        return assign(edit_list<engrave::Pitch>(value, path, edit_entry_pitch));
    } else if constexpr (loia::SameAs<T, loia::Vec<engrave::DrumKey>>) {
        return assign(edit_list<engrave::DrumKey>(value, path, edit_drum_key));
    } else if constexpr (loia::SameAs<T, loia::Vec<engrave::Ref>>) {
        return assign(edit_list<engrave::Ref>(
            value, path, [&](loia::JsonRef part, loia::StrView at) { return edit_ref_operand(part, spec.kind, at, ctx.index); }));
    } else if constexpr (loia::SameAs<T, loia::Vec<i32>>) {
        return assign(
            edit_list<i32>(value, path, [&](loia::JsonRef n, loia::StrView at) { return edit_integer(n, at, op_int_range(spec.kind)); }));
    } else if constexpr (loia::SameAs<T, engrave::Value>) {
        return assign(edit_property_value(op, spec.kind == OpFieldKind::STYLE_VALUE ? "style" : "property", ctx.path, ctx.catalogue));
    } else if constexpr (loia::SameAs<T, loia::Vec<loia::Pair<loia::String, engrave::Value>>>) {
        using Prop = loia::Pair<loia::String, engrave::Value>;
        return assign(edit_list<Prop>(value, path, [&](loia::JsonRef prop, loia::StrView at) -> Result<Prop> {
            auto wire = decode_as<NamedPropWire>(prop, at);
            if (!wire) return loia::Unexpected(loia::move(wire.error()));
            auto decoded = edit_property_value(prop, "name", at, ctx.catalogue);
            if (!decoded) return loia::Unexpected(loia::move(decoded.error()));
            return Prop{loia::move(wire->name), loia::move(*decoded)};
        }));
    } else {
        static_assert(sizeof(T) == 0, "unsupported op field type");
    }
}

template <auto Accessor, class OpT>
Result<void> decode_bound_field(loia::JsonRef op_json, loia::JsonRef value, const OpFieldBind<Accessor> &binding, OpT &op,
                                loia::StrView path, const EditDecodeContext &ctx) {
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
    OpT op{};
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

// The add_marking object as the operation it lowers to: an AddMark, or an AddText for a tempo.
Result<engrave::Op> decode_marking(loia::JsonRef j, const EditDecodeContext &ctx, bool tagged = true);

template <class OpT>
Result<engrave::Op> decode_typed_op(loia::JsonRef j, const EditDecodeContext &ctx) {
    if constexpr (loia::SameAs<OpT, engrave::AddMark>) {
        return decode_marking(j, ctx);
    } else {
        auto op = decode_op_fields<OpT>(j, ctx);
        if (!op) return loia::Unexpected(loia::move(op.error()));
        return engrave::Op{loia::move(*op)};
    }
}

template <usize Offset, usize... I>
bool decode_op_range(loia::StrView name, loia::JsonRef j, const EditDecodeContext &ctx, Result<engrave::Op> &out, loia::IndexSeq<I...>) {
    return ((name == OpTraits<loia::variant_alternative_t<Offset + I, engrave::Op>>::name &&
             (out = decode_typed_op<loia::variant_alternative_t<Offset + I, engrave::Op>>(j, ctx), true)) ||
            ...);
}

} // namespace music::api::detail
