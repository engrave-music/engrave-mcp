#include <cassert>
#include <tuple>

#include <base/fmt.h>
#include <base/optional.h>
#include <base/span.h>
#include <base/str_view.h>
#include <base/string.h>
#include <base/traits.h>
#include <base/utility.h>
#include <base/vec.h>

#include "api_json_internal.h"

namespace music::api {

namespace {

// Which selector forms an operand accepts besides an EID, a segment address or an OpRef.
enum struct Operand { STRICT, MEASURE, STAFF, POSITION };

struct DecodeContext {
    usize index;
    const base::String &path;
    const ValueCatalogue &catalogue;
};

Result<engrave::Ref> decode_ref_operand(const Json &input, base::StrView key, Operand kind, const DecodeContext &ctx) {
    // validate_op admits integers only for measure and staff operands, and only positive ones.
    if (input.is_number() && kind == Operand::MEASURE) return engrave::MeasureIndex{json_as<i32>(input) - 1};
    if (input.is_number() && kind == Operand::STAFF) return engrave::StaffIndex{json_as<i32>(input) - 1};
    if (kind == Operand::POSITION && detail::is_relative_position(input)) {
        auto position = detail::relative_position(input);
        if (!position) {
            return base::Unexpected(detail::invalid_error(base::format("{}.{}: {}", ctx.path, key, position.error().message)));
        }
        return *position;
    }
    auto r = detail::ref(input, true, ctx.index);
    if (!r) {
        return base::Unexpected(
            detail::invalid_error(base::format("{}.{}: {}; expected an EID or earlier op", ctx.path, key, r.error().message)));
    }
    return r;
}

Result<engrave::Value> decode_property_value(const Json &object, base::StrView field, base::StrView at, const ValueCatalogue &catalogue) {
    const auto &table = field == "style" ? catalogue.styles : catalogue.properties;
    const auto key = json_sv(json_at(object, field));
    auto found = table.find(key);
    if (found == table.end()) {
        return base::Unexpected(detail::invalid_error(base::format("{}.{}: unknown descriptor; expected a catalogue entry", at, field)));
    }
    return detail::value(json_at(object, "value"), found->second, base::format("{}.value", at));
}

Operand operand_for(OpFieldKind kind) {
    switch (kind) {
        case OpFieldKind::EDIT_REF:
        case OpFieldKind::PART_REF: return Operand::STRICT;
        case OpFieldKind::MEASURE_REF: return Operand::MEASURE;
        case OpFieldKind::STAFF_REF: return Operand::STAFF;
        case OpFieldKind::ANCHOR: return Operand::POSITION;
        default: assert(false); base::unreachable();
    }
}

template <class FieldT>
Result<void> decode_field(const Json &j, const OpFieldSpec &spec, FieldT &target, const DecodeContext &ctx) {
    using T = base::remove_cvref_t<FieldT>;
    if (!spec.required && !j.contains(spec.name)) return {};

    if constexpr (base::SameAs<T, engrave::Ref> || base::SameAs<T, base::Optional<engrave::Ref>> || base::SameAs<T, engrave::MeasureEnd>) {
        auto r = decode_ref_operand(json_at(j, spec.name), spec.name, operand_for(spec.kind), ctx);
        if (!r) return base::Unexpected(base::move(r.error()));
        if constexpr (base::SameAs<T, engrave::MeasureEnd>) {
            target = engrave::MeasureEnd{base::move(*r)};
        } else {
            target = base::move(*r);
        }
    } else if constexpr (base::SameAs<T, engrave::EditAddress>) {
        auto decoded = detail::edit_address(json_at(j, spec.name));
        if (!decoded) {
            return base::Unexpected(detail::invalid_error(base::format("{}.{}: {}", ctx.path, spec.name, decoded.error().message)));
        }
        target = base::move(*decoded);
    } else if constexpr (base::SameAs<T, engrave::EntryAddress>) {
        auto decoded = detail::edit_address(json_at(j, spec.name));
        if (!decoded) {
            return base::Unexpected(detail::invalid_error(base::format("{}.{}: {}", ctx.path, spec.name, decoded.error().message)));
        }
        if (auto *relative = std::get_if<engrave::RelativePosition>(&*decoded)) {
            target = *relative;
        } else if (auto *segment = std::get_if<engrave::SegmentAddress>(&std::get<engrave::Address>(*decoded))) {
            target = *segment;
        } else {
            return base::Unexpected(
                detail::invalid_error(base::format("{}.{}: unsupported address; expected a segment", ctx.path, spec.name)));
        }
    } else if constexpr (base::SameAs<T, base::Optional<engrave::ScoreSel>>) {
        auto decoded = detail::score(j);
        if (!decoded) return base::Unexpected(base::move(decoded.error()));
        target = *decoded;
    } else if constexpr (base::SameAs<T, engrave::Fraction> || base::SameAs<T, base::Optional<engrave::Fraction>>) {
        auto parsed = detail::fraction(json_at(j, spec.name));
        if (!parsed) return base::Unexpected(base::move(parsed.error()));
        target = *parsed;
    } else if constexpr (base::SameAs<T, base::String>) {
        const auto text = json_sv(json_at(j, spec.name));
        if (spec.kind == OpFieldKind::XML_LONG_TEXT) {
            if (auto ok = detail::validate_xml_text(text); !ok) {
                return base::Unexpected(
                    detail::invalid_error(base::format("{}.{}: invalid XML character; expected XML 1.0 text", ctx.path, spec.name)));
            }
        }
        target = base::String(text);
    } else if constexpr (base::SameAs<T, engrave::GraceKind>) {
        auto kind = detail::grace_kind(json_sv(json_at(j, spec.name)));
        if (!kind) {
            return base::Unexpected(
                detail::invalid_error(base::format("{}.{}: invalid choice; expected a listed grace kind", ctx.path, spec.name)));
        }
        target = *kind;
    } else if constexpr (base::SameAs<T, bool> || base::SameAs<T, base::Optional<bool>>) {
        target = json_as<bool>(json_at(j, spec.name));
    } else if constexpr (base::SameAs<T, int> || base::SameAs<T, base::Optional<int>>) {
        target = json_as<i32>(json_at(j, spec.name));
    } else if constexpr (base::SameAs<T, base::Vec<engrave::Pitch>>) {
        for (const auto &p : json_at(j, spec.name).elements()) {
            target.push_back({json_as<i32>(p["pitch"]), p.contains("tpc") ? base::Optional<i32>(json_as<i32>(p["tpc"])) : base::nullopt});
        }
    } else if constexpr (base::SameAs<T, base::Vec<engrave::DrumKey>>) {
        for (const auto &key : json_at(j, spec.name).elements()) target.push_back({json_as<int>(key)});
    } else if constexpr (base::SameAs<T, base::Vec<engrave::Ref>>) {
        for (const auto &p : json_at(j, spec.name).elements()) {
            auto r = detail::ref(p, true, ctx.index);
            if (!r) return base::Unexpected(base::move(r.error()));
            target.push_back(base::move(*r));
        }
    } else if constexpr (base::SameAs<T, base::Vec<int>>) {
        for (const auto &n : json_at(j, spec.name).elements()) target.push_back(json_as<int>(n));
    } else if constexpr (base::SameAs<T, engrave::Value>) {
        const base::StrView descriptor = spec.kind == OpFieldKind::STYLE_VALUE ? "style" : "property";
        auto val = decode_property_value(j, descriptor, ctx.path, ctx.catalogue);
        if (!val) return base::Unexpected(base::move(val.error()));
        target = base::move(*val);
    } else if constexpr (base::SameAs<T, base::Vec<base::Pair<base::String, engrave::Value>>>) {
        for (const auto &item : json_at(j, spec.name).elements()) {
            auto val = decode_property_value(item, "name", base::format("{}.props[{}]", ctx.path, target.size()), ctx.catalogue);
            if (!val) return base::Unexpected(base::move(val.error()));
            target.emplace_back(json_string(item["name"]), base::move(*val));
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
            base::ignore = (((status = decode_bound_field(j, binding, op, ctx)), static_cast<bool>(status)) && ...);
        },
        OpTraits<OpT>::bindings);
    if (!status) return base::Unexpected(base::move(status.error()));
    return engrave::Op{base::move(op)};
}

template <usize... I>
Result<engrave::Op> decode_by_name(base::StrView name, const Json &j, const DecodeContext &ctx, base::IndexSeq<I...>) {
    Result<engrave::Op> out = base::Unexpected(detail::invalid_error("unknown operation"));
    base::ignore = ((name == OpTraits<std::variant_alternative_t<I, engrave::Op>>::name ?
                         (out = decode_typed_op<std::variant_alternative_t<I, engrave::Op>>(j, ctx), true) :
                         false) ||
                    ...);
    return out;
}

Result<engrave::Op> decode_op(const Json &j, usize index, const ValueCatalogue &catalogue) {
    if (auto ok = detail::validate_op(j, index); !ok) return base::Unexpected(base::move(ok.error()));
    const auto name = json_sv(json_at(j, "op"));
    const auto path = base::format("ops[{}]", index);
    return decode_by_name(name, j, DecodeContext{index, path, catalogue}, base::MakeIndexSeq<std::variant_size_v<engrave::Op>>{});
}

} // namespace

namespace detail {

Result<engrave::Batch> decode_batch(base::Span<const Json> ops, const ValueCatalogue &catalogue) {
    if (ops.size() > 1024) {
        return base::Unexpected(HostError{"InvalidArgument", "ops must be an array of at most 1024 operations"});
    }
    engrave::Batch batch;
    batch.ops.reserve(ops.size());
    for (usize i = 0; i < ops.size(); ++i) {
        auto op = decode_op(ops[i], i, catalogue);
        if (!op) {
            auto err = base::move(op.error());
            err.op_index = i;
            return base::Unexpected(base::move(err));
        }
        batch.ops.push_back(base::move(*op));
    }
    return batch;
}

} // namespace detail

Result<engrave::Batch> decode_batch(const Json &ops, const ValueCatalogue &catalogue) {
    const auto *ops_arr = ops.try_array();
    if (!ops_arr) {
        return base::Unexpected(HostError{"InvalidArgument", "ops must be an array of at most 1024 operations"});
    }
    return detail::decode_batch(base::Span<const Json>(ops_arr->data(), ops_arr->size()), catalogue);
}

} // namespace music::api
