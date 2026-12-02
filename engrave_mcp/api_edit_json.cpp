#include <loia/fmt.h>
#include <loia/optional.h>
#include <loia/span.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/traits.h>
#include <loia/tuple.h>
#include <loia/utility.h>
#include <loia/variant.h>
#include <loia/vec.h>

#include "api_json_internal.h"
#include "op_defs.h"

namespace music::api {

namespace {

using detail::decode_as;
using detail::field_error;
using detail::invalid_error;
using loia::JsonRef;
using loia::StrView;

struct DecodeContext {
    usize index; // an OpRef may only name an operation before this one
    StrView path;
    const ValueCatalogue &catalogue;
};

loia::String child(StrView path, StrView key) { return loia::format("{}.{}", path, key); }

loia::String element(StrView path, usize i) { return loia::format("{}[{}]", path, i); }

Result<i32> integer(JsonRef j, StrView path, loia::Pair<i32, i32> range) {
    const auto value = j.try_int<i32>();
    if (!value || *value < range.first || *value > range.second) {
        return loia::Unexpected(invalid_error(loia::format("{}: invalid integer; expected {}..{}", path, range.first, range.second)));
    }
    return *value;
}

template <class T, class Decode>
Result<loia::Vec<T>> list(JsonRef j, StrView path, Decode &&decode) {
    if (!j.is_array()) return loia::Unexpected(field_error(path, "wrong type", "an array"));
    const auto elements = j.elements();
    loia::Vec<T> out;
    out.reserve(elements.size());
    for (usize i = 0; i < elements.size(); ++i) {
        auto decoded = decode(JsonRef(elements[i]), element(path, i).view());
        if (!decoded) return loia::Unexpected(loia::move(decoded.error()));
        out.push_back(loia::move(*decoded));
    }
    return out;
}

// Edit operands accept only segment addresses: the engine refuses to edit layout.
Result<engrave::SegmentAddress> segment(JsonRef j, StrView path) {
    if (j["kind"].try_str() != loia::Optional<StrView>("segment")) {
        return loia::Unexpected(field_error(child(path, "kind"), "address not editable", "segment"));
    }
    auto wire = decode_as<detail::SegmentAddressWire>(j, path);
    if (!wire) return loia::Unexpected(loia::move(wire.error()));
    return detail::segment_from_wire(loia::move(*wire));
}

Result<engrave::RelativePosition> relative(JsonRef j, StrView path) {
    auto wire = decode_as<detail::RelativePositionWire>(j, path);
    if (!wire) return loia::Unexpected(loia::move(wire.error()));
    return detail::relative_from_wire(*wire);
}

Result<engrave::Ref> edit_ref(JsonRef j, StrView path, usize before) {
    if (j.is_string()) {
        auto id = decode_as<engrave::ElementId>(j, path);
        if (!id) return loia::Unexpected(loia::move(id.error()));
        return engrave::Ref{*id};
    }
    if (j.is_object() && j.contains("kind")) {
        auto address = segment(j, path);
        if (!address) return loia::Unexpected(loia::move(address.error()));
        return engrave::Ref{engrave::Address{loia::move(*address)}};
    }
    auto wire = decode_as<detail::OpRefWire>(j, path);
    if (!wire) return loia::Unexpected(loia::move(wire.error()));
    const auto op = static_cast<usize>(wire->from_op);
    if (op >= before) {
        return loia::Unexpected(
            invalid_error(loia::format("{}: OpRef must refer to an earlier operation; expected an EID or earlier op", path)));
    }
    return engrave::Ref{engrave::OpRef{op, static_cast<usize>(wire->item)}};
}

// A bare number is a 1-based bar or staff that the engine resolves when the operation runs.
template <class Index>
Result<engrave::Ref> ordinal(JsonRef j, StrView path, usize before) {
    if (j.is_number()) {
        auto n = integer(j, path, {1, max_i32});
        if (!n) return loia::Unexpected(loia::move(n.error()));
        return engrave::Ref{Index{*n - 1}};
    }
    if (j.is_object() && j.contains("kind")) {
        return loia::Unexpected(field_error(path, "address not accepted", "a 1-based number, EID or {from_op,item}"));
    }
    return edit_ref(j, path, before);
}

Result<engrave::Ref> anchor(JsonRef j, StrView path, usize before) {
    if (j.is_object() && !j.contains("kind") && !j.contains("from_op")) {
        auto position = relative(j, path);
        if (!position) return loia::Unexpected(loia::move(position.error()));
        return engrave::Ref{*position};
    }
    return edit_ref(j, path, before);
}

Result<engrave::Ref> ref_operand(JsonRef j, OpFieldKind kind, StrView path, usize before) {
    switch (kind) {
        case OpFieldKind::MEASURE_REF: return ordinal<engrave::MeasureIndex>(j, path, before);
        case OpFieldKind::STAFF_REF: return ordinal<engrave::StaffIndex>(j, path, before);
        case OpFieldKind::ANCHOR: return anchor(j, path, before);
        default: return edit_ref(j, path, before);
    }
}

// EditAddress or EntryAddress: a compact position or a segment address.
template <class Position>
Result<Position> position(JsonRef j, StrView path) {
    if (!j.is_object()) return loia::Unexpected(field_error(path, "wrong type", "a compact position or segment address"));
    if (!j.contains("kind")) {
        auto compact = relative(j, path);
        if (!compact) return loia::Unexpected(loia::move(compact.error()));
        return Position{*compact};
    }
    auto address = segment(j, path);
    if (!address) return loia::Unexpected(loia::move(address.error()));
    if constexpr (loia::SameAs<Position, engrave::EditAddress>) {
        return Position{engrave::Address{loia::move(*address)}};
    } else {
        return Position{loia::move(*address)};
    }
}

Result<loia::String> text(JsonRef j, StrView path, OpFieldKind kind) {
    if (kind != OpFieldKind::XML_LONG_TEXT) {
        auto wire = decode_as<detail::WireText<text_max_chars>>(j, path);
        if (!wire) return loia::Unexpected(loia::move(wire.error()));
        return loia::move(wire->value);
    }
    auto wire = decode_as<detail::WireText<long_text_max_chars>>(j, path);
    if (!wire) return loia::Unexpected(loia::move(wire.error()));
    if (!detail::validate_xml_text(wire->value)) {
        return loia::Unexpected(invalid_error(loia::format("{}: invalid XML character; expected XML 1.0 text", path)));
    }
    return loia::move(wire->value);
}

// `object[descriptor]` names a catalogue entry whose kind types `object["value"]`.
Result<engrave::Value> property_value(JsonRef object, StrView descriptor, StrView at, const ValueCatalogue &catalogue) {
    const auto &table = descriptor == "style" ? catalogue.styles : catalogue.properties;
    const auto key = object[descriptor].try_str();
    const auto found = key ? table.find(*key) : table.end();
    if (found == table.end()) {
        return loia::Unexpected(invalid_error(loia::format("{}.{}: unknown descriptor; expected a catalogue entry", at, descriptor)));
    }
    return detail::value(object["value"], found->second, loia::format("{}.value", at));
}

template <class T>
Result<void> decode_field(JsonRef op, JsonRef value, const OpFieldSpec &spec, T &target, StrView path, const DecodeContext &ctx) {
    const auto assign = [&](auto decoded) -> Result<void> {
        if (!decoded) return loia::Unexpected(loia::move(decoded.error()));
        target = loia::move(*decoded);
        return {};
    };
    if constexpr (loia::SameAs<T, engrave::Ref> || loia::SameAs<T, loia::Optional<engrave::Ref>>) {
        return assign(ref_operand(value, spec.kind, path, ctx.index));
    } else if constexpr (loia::SameAs<T, engrave::MeasureEnd>) {
        auto measure = ref_operand(value, spec.kind, path, ctx.index);
        if (!measure) return loia::Unexpected(loia::move(measure.error()));
        target = engrave::MeasureEnd{loia::move(*measure)};
        return {};
    } else if constexpr (loia::SameAs<T, engrave::EditAddress> || loia::SameAs<T, engrave::EntryAddress>) {
        return assign(position<T>(value, path));
    } else if constexpr (loia::SameAs<T, loia::Optional<engrave::ScoreSel>>) {
        auto excerpt = decode_as<engrave::ElementId>(value, path);
        if (!excerpt) return loia::Unexpected(loia::move(excerpt.error()));
        target = engrave::ScoreSel{*excerpt};
        return {};
    } else if constexpr (loia::SameAs<T, engrave::Fraction> || loia::SameAs<T, loia::Optional<engrave::Fraction>>) {
        return assign(decode_as<engrave::Fraction>(value, path));
    } else if constexpr (loia::SameAs<T, loia::String>) {
        return assign(text(value, path, spec.kind));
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
        return assign(integer(value, path, op_int_range(spec.kind)));
    } else if constexpr (loia::SameAs<T, loia::Vec<engrave::Pitch>>) {
        return assign(list<engrave::Pitch>(value, path, [](JsonRef note, StrView at) -> Result<engrave::Pitch> {
            auto wire = decode_as<detail::MidiNoteWire>(note, at);
            if (!wire) return loia::Unexpected(loia::move(wire.error()));
            return engrave::Pitch{wire->pitch, wire->tpc};
        }));
    } else if constexpr (loia::SameAs<T, loia::Vec<engrave::DrumKey>>) {
        return assign(list<engrave::DrumKey>(value, path, [&](JsonRef key, StrView at) -> Result<engrave::DrumKey> {
            auto n = integer(key, at, op_int_range(spec.kind));
            if (!n) return loia::Unexpected(loia::move(n.error()));
            return engrave::DrumKey{*n};
        }));
    } else if constexpr (loia::SameAs<T, loia::Vec<engrave::Ref>>) {
        return assign(list<engrave::Ref>(value, path, [&](JsonRef part, StrView at) { return edit_ref(part, at, ctx.index); }));
    } else if constexpr (loia::SameAs<T, loia::Vec<i32>>) {
        return assign(list<i32>(value, path, [&](JsonRef n, StrView at) { return integer(n, at, op_int_range(spec.kind)); }));
    } else if constexpr (loia::SameAs<T, engrave::Value>) {
        return assign(property_value(op, spec.kind == OpFieldKind::STYLE_VALUE ? "style" : "property", ctx.path, ctx.catalogue));
    } else if constexpr (loia::SameAs<T, loia::Vec<loia::Pair<loia::String, engrave::Value>>>) {
        using Prop = loia::Pair<loia::String, engrave::Value>;
        return assign(list<Prop>(value, path, [&](JsonRef prop, StrView at) -> Result<Prop> {
            auto wire = decode_as<detail::NamedPropWire>(prop, at);
            if (!wire) return loia::Unexpected(loia::move(wire.error()));
            auto decoded = property_value(prop, "name", at, ctx.catalogue);
            if (!decoded) return loia::Unexpected(loia::move(decoded.error()));
            return Prop{loia::move(wire->name), loia::move(*decoded)};
        }));
    } else {
        static_assert(sizeof(T) == 0, "unsupported op field type");
    }
}

template <auto Accessor, class OpT>
Result<void> decode_bound_field(JsonRef op_json, JsonRef value, const OpFieldBind<Accessor> &binding, OpT &op, StrView path,
                                const DecodeContext &ctx) {
    return decode_field(op_json, value, binding.spec, access_op_member<Accessor>(op), path, ctx);
}

// Missing fields are reported first; then each member is decoded in key order, so the first
// unknown or invalid key names the error.
template <class OpT>
Result<engrave::Op> decode_typed_op(JsonRef j, const DecodeContext &ctx) {
    for (const OpFieldSpec &field : detail::op_fields_storage<OpT>) {
        if (field.required && !j.contains(field.name)) {
            return loia::Unexpected(field_error(child(ctx.path, field.name), "missing field", "a value"));
        }
    }
    OpT op{};
    for (const auto &[key, value] : j.members()) {
        const StrView name = key.view();
        if (name == "op") continue;
        const auto path = child(ctx.path, name);
        bool known = false;
        Result<void> status{};
        loia::apply(
            [&](const auto &...binding) {
                loia::ignore = ((binding.spec.name == name &&
                                 (known = true, status = decode_bound_field(j, JsonRef(value), binding, op, path.view(), ctx), true)) ||
                                ...);
            },
            OpTraits<OpT>::bindings);
        if (!known) return loia::Unexpected(field_error(path, "unknown field", "a supported parameter"));
        if (!status) return loia::Unexpected(loia::move(status.error()));
    }
    return engrave::Op{loia::move(op)};
}

template <usize... I>
void decode_by_name(StrView name, JsonRef j, const DecodeContext &ctx, Result<engrave::Op> &out, loia::IndexSeq<I...>) {
    loia::ignore = ((name == OpTraits<loia::variant_alternative_t<I, engrave::Op>>::name &&
                     (out = decode_typed_op<loia::variant_alternative_t<I, engrave::Op>>(j, ctx), true)) ||
                    ...);
}

Result<engrave::Op> decode_op(JsonRef j, usize index, const ValueCatalogue &catalogue) {
    const auto path = loia::format("ops[{}]", index);
    const auto op_path = child(path, "op");
    if (!j.is_object() || !j.contains("op")) return loia::Unexpected(field_error(op_path, "missing operation", "an operation name"));
    Result<engrave::Op> out = loia::Unexpected(field_error(op_path, "unknown operation", "a runtime_info ops entry"));
    if (const auto name = j["op"].try_str()) {
        decode_by_name(*name, j, DecodeContext{index, path, catalogue}, out, loia::MakeIndexSeq<loia::variant_size_v<engrave::Op>>{});
    }
    return out;
}

} // namespace

Result<engrave::Batch> decode_batch(loia::Span<const Json> ops, const ValueCatalogue &catalogue) {
    if (ops.size() > batch_max_ops) {
        return loia::Unexpected(invalid_error(loia::format("ops must be an array of at most {} operations", batch_max_ops)));
    }
    engrave::Batch batch;
    batch.ops.reserve(ops.size());
    for (usize i = 0; i < ops.size(); ++i) {
        auto op = decode_op(JsonRef(ops[i]), i, catalogue);
        if (!op) {
            auto err = loia::move(op.error());
            err.op_index = i;
            return loia::Unexpected(loia::move(err));
        }
        batch.ops.push_back(loia::move(*op));
    }
    return batch;
}

} // namespace music::api
