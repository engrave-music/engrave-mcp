#include <cassert>
#include <tuple>

#include <loia/fmt.h>
#include <loia/optional.h>
#include <loia/span.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/traits.h>
#include <loia/utility.h>
#include <loia/vec.h>

#include "api_json_internal.h"

namespace music::api {

namespace {

// Which selector forms an operand accepts besides an EID, a segment address or an OpRef.
enum struct Operand { STRICT, MEASURE, STAFF, POSITION };

struct DecodeContext {
    usize index;
    const loia::String &path;
    const ValueCatalogue &catalogue;
};

Result<engrave::Ref> decode_ref_operand(const Json &input, loia::StrView key, Operand kind, const DecodeContext &ctx) {
    // validate_op admits integers only for measure and staff operands, and only positive ones.
    if (input.is_number() && kind == Operand::MEASURE) return engrave::MeasureIndex{json_as<i32>(input) - 1};
    if (input.is_number() && kind == Operand::STAFF) return engrave::StaffIndex{json_as<i32>(input) - 1};
    if (kind == Operand::POSITION && detail::is_relative_position(input)) {
        auto position = detail::relative_position(input);
        if (!position) {
            return loia::Unexpected(detail::invalid_error(loia::format("{}.{}: {}", ctx.path, key, position.error().message)));
        }
        return *position;
    }
    auto r = detail::ref(input, true, ctx.index);
    if (!r) {
        return loia::Unexpected(
            detail::invalid_error(loia::format("{}.{}: {}; expected an EID or earlier op", ctx.path, key, r.error().message)));
    }
    return r;
}

Result<engrave::Value> decode_property_value(const Json &object, loia::StrView field, loia::StrView at, const ValueCatalogue &catalogue) {
    const auto &table = field == "style" ? catalogue.styles : catalogue.properties;
    const auto key = json_sv(json_at(object, field));
    auto found = table.find(key);
    if (found == table.end()) {
        return loia::Unexpected(detail::invalid_error(loia::format("{}.{}: unknown descriptor; expected a catalogue entry", at, field)));
    }
    return detail::value(json_at(object, "value"), found->second, loia::format("{}.value", at));
}

Operand operand_for(OpFieldKind kind) {
    switch (kind) {
        case OpFieldKind::EDIT_REF:
        case OpFieldKind::PART_REF: return Operand::STRICT;
        case OpFieldKind::MEASURE_REF: return Operand::MEASURE;
        case OpFieldKind::STAFF_REF: return Operand::STAFF;
        case OpFieldKind::ANCHOR: return Operand::POSITION;
        default: assert(false); loia::unreachable();
    }
}

template <class FieldT>
Result<void> decode_field(const Json &j, const OpFieldSpec &spec, FieldT &target, const DecodeContext &ctx) {
    using T = loia::remove_cvref_t<FieldT>;
    if (!spec.required && !j.contains(spec.name)) return {};

    if constexpr (loia::SameAs<T, engrave::Ref> || loia::SameAs<T, loia::Optional<engrave::Ref>> || loia::SameAs<T, engrave::MeasureEnd>) {
        auto r = decode_ref_operand(json_at(j, spec.name), spec.name, operand_for(spec.kind), ctx);
        if (!r) return loia::Unexpected(loia::move(r.error()));
        if constexpr (loia::SameAs<T, engrave::MeasureEnd>) {
            target = engrave::MeasureEnd{loia::move(*r)};
        } else {
            target = loia::move(*r);
        }
    } else if constexpr (loia::SameAs<T, engrave::EditAddress>) {
        auto decoded = detail::edit_address(json_at(j, spec.name));
        if (!decoded) {
            return loia::Unexpected(detail::invalid_error(loia::format("{}.{}: {}", ctx.path, spec.name, decoded.error().message)));
        }
        target = loia::move(*decoded);
    } else if constexpr (loia::SameAs<T, engrave::EntryAddress>) {
        auto decoded = detail::edit_address(json_at(j, spec.name));
        if (!decoded) {
            return loia::Unexpected(detail::invalid_error(loia::format("{}.{}: {}", ctx.path, spec.name, decoded.error().message)));
        }
        if (auto *relative = std::get_if<engrave::RelativePosition>(&*decoded)) {
            target = *relative;
        } else if (auto *segment = std::get_if<engrave::SegmentAddress>(&std::get<engrave::Address>(*decoded))) {
            target = *segment;
        } else {
            return loia::Unexpected(
                detail::invalid_error(loia::format("{}.{}: unsupported address; expected a segment", ctx.path, spec.name)));
        }
    } else if constexpr (loia::SameAs<T, loia::Optional<engrave::ScoreSel>>) {
        auto decoded = detail::score(j);
        if (!decoded) return loia::Unexpected(loia::move(decoded.error()));
        target = *decoded;
    } else if constexpr (loia::SameAs<T, engrave::Fraction> || loia::SameAs<T, loia::Optional<engrave::Fraction>>) {
        auto parsed = detail::fraction(json_at(j, spec.name));
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        target = *parsed;
    } else if constexpr (loia::SameAs<T, loia::String>) {
        const auto text = json_sv(json_at(j, spec.name));
        if (spec.kind == OpFieldKind::XML_LONG_TEXT) {
            if (auto ok = detail::validate_xml_text(text); !ok) {
                return loia::Unexpected(
                    detail::invalid_error(loia::format("{}.{}: invalid XML character; expected XML 1.0 text", ctx.path, spec.name)));
            }
        }
        target = loia::String(text);
    } else if constexpr (loia::SameAs<T, engrave::GraceKind>) {
        auto kind = detail::grace_kind(json_sv(json_at(j, spec.name)));
        if (!kind) {
            return loia::Unexpected(
                detail::invalid_error(loia::format("{}.{}: invalid choice; expected a listed grace kind", ctx.path, spec.name)));
        }
        target = *kind;
    } else if constexpr (loia::SameAs<T, bool> || loia::SameAs<T, loia::Optional<bool>>) {
        target = json_as<bool>(json_at(j, spec.name));
    } else if constexpr (loia::SameAs<T, int> || loia::SameAs<T, loia::Optional<int>>) {
        target = json_as<i32>(json_at(j, spec.name));
    } else if constexpr (loia::SameAs<T, loia::Vec<engrave::Pitch>>) {
        for (const auto &p : json_at(j, spec.name).elements()) {
            target.push_back({json_as<i32>(p["pitch"]), p.contains("tpc") ? loia::Optional<i32>(json_as<i32>(p["tpc"])) : loia::nullopt});
        }
    } else if constexpr (loia::SameAs<T, loia::Vec<engrave::DrumKey>>) {
        for (const auto &key : json_at(j, spec.name).elements()) target.push_back({json_as<int>(key)});
    } else if constexpr (loia::SameAs<T, loia::Vec<engrave::Ref>>) {
        for (const auto &p : json_at(j, spec.name).elements()) {
            auto r = detail::ref(p, true, ctx.index);
            if (!r) return loia::Unexpected(loia::move(r.error()));
            target.push_back(loia::move(*r));
        }
    } else if constexpr (loia::SameAs<T, loia::Vec<int>>) {
        for (const auto &n : json_at(j, spec.name).elements()) target.push_back(json_as<int>(n));
    } else if constexpr (loia::SameAs<T, engrave::Value>) {
        const loia::StrView descriptor = spec.kind == OpFieldKind::STYLE_VALUE ? "style" : "property";
        auto val = decode_property_value(j, descriptor, ctx.path, ctx.catalogue);
        if (!val) return loia::Unexpected(loia::move(val.error()));
        target = loia::move(*val);
    } else if constexpr (loia::SameAs<T, loia::Vec<loia::Pair<loia::String, engrave::Value>>>) {
        for (const auto &item : json_at(j, spec.name).elements()) {
            auto val = decode_property_value(item, "name", loia::format("{}.props[{}]", ctx.path, target.size()), ctx.catalogue);
            if (!val) return loia::Unexpected(loia::move(val.error()));
            target.emplace_back(json_string(item["name"]), loia::move(*val));
        }
    } else {
        static_assert(sizeof(T) == 0, "unsupported op field type");
    }
    return {};
}

template <auto Accessor, class OpT>
Result<void> decode_bound_field(const Json &j, const OpFieldBind<Accessor> &binding, OpT &op, const DecodeContext &ctx) {
    return decode_field(j, binding.spec, access_op_member<Accessor>(op), ctx);
}

template <class OpT>
Result<engrave::Op> decode_typed_op(const Json &j, const DecodeContext &ctx) {
    OpT op{};
    Result<void> status{};
    std::apply(
        [&](const auto &...binding) {
            loia::ignore = (((status = decode_bound_field(j, binding, op, ctx)), static_cast<bool>(status)) && ...);
        },
        OpTraits<OpT>::bindings);
    if (!status) return loia::Unexpected(loia::move(status.error()));
    return engrave::Op{loia::move(op)};
}

template <usize... I>
Result<engrave::Op> decode_by_name(loia::StrView name, const Json &j, const DecodeContext &ctx, loia::IndexSeq<I...>) {
    Result<engrave::Op> out = loia::Unexpected(detail::invalid_error("unknown operation"));
    loia::ignore = ((name == OpTraits<std::variant_alternative_t<I, engrave::Op>>::name ?
                         (out = decode_typed_op<std::variant_alternative_t<I, engrave::Op>>(j, ctx), true) :
                         false) ||
                    ...);
    return out;
}

Result<engrave::Op> decode_op(const Json &j, usize index, const ValueCatalogue &catalogue) {
    if (auto ok = detail::validate_op(j, index); !ok) return loia::Unexpected(loia::move(ok.error()));
    const auto name = json_sv(json_at(j, "op"));
    const auto path = loia::format("ops[{}]", index);
    return decode_by_name(name, j, DecodeContext{index, path, catalogue}, loia::MakeIndexSeq<std::variant_size_v<engrave::Op>>{});
}

} // namespace

namespace detail {

Result<engrave::Batch> decode_batch(loia::Span<const Json> ops, const ValueCatalogue &catalogue) {
    if (ops.size() > 1024) {
        return loia::Unexpected(HostError{"InvalidArgument", "ops must be an array of at most 1024 operations"});
    }
    engrave::Batch batch;
    batch.ops.reserve(ops.size());
    for (usize i = 0; i < ops.size(); ++i) {
        auto op = decode_op(ops[i], i, catalogue);
        if (!op) {
            auto err = loia::move(op.error());
            err.op_index = i;
            return loia::Unexpected(loia::move(err));
        }
        batch.ops.push_back(loia::move(*op));
    }
    return batch;
}

} // namespace detail

Result<engrave::Batch> decode_batch(const Json &ops, const ValueCatalogue &catalogue) {
    const auto *ops_arr = ops.try_array();
    if (!ops_arr) {
        return loia::Unexpected(HostError{"InvalidArgument", "ops must be an array of at most 1024 operations"});
    }
    return detail::decode_batch(loia::Span<const Json>(ops_arr->data(), ops_arr->size()), catalogue);
}

} // namespace music::api
