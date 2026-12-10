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

// A bare number is a 1-based bar or staff that the engine resolves when the operation runs.
template <class Index>
Result<engrave::Ref> ordinal(JsonRef j, StrView path, usize before) {
    if (j.is_number()) {
        auto n = edit_integer(j, path, {1, max_i32});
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
        auto position = edit_relative(j, path);
        if (!position) return loia::Unexpected(loia::move(position.error()));
        return engrave::Ref{*position};
    }
    return edit_ref(j, path, before);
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

Result<engrave::RelativePosition> edit_relative(JsonRef j, StrView path) {
    auto wire = decode_as<RelativePositionWire>(j, path);
    if (!wire) return loia::Unexpected(loia::move(wire.error()));
    return relative_from_wire(*wire);
}

Result<engrave::Ref> edit_ref(JsonRef j, StrView path, usize before) {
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
    if (op >= before) {
        return loia::Unexpected(
            invalid_error(loia::format("{}: OpRef must refer to an earlier operation; expected an EID or earlier op", path)));
    }
    return engrave::Ref{engrave::OpRef{op, static_cast<usize>(wire->item)}};
}

Result<engrave::Ref> edit_ref_operand(JsonRef j, OpFieldKind kind, StrView path, usize before) {
    switch (kind) {
        case OpFieldKind::MEASURE_REF: return ordinal<engrave::MeasureIndex>(j, path, before);
        case OpFieldKind::STAFF_REF: return ordinal<engrave::StaffIndex>(j, path, before);
        case OpFieldKind::ANCHOR: return anchor(j, path, before);
        default: return edit_ref(j, path, before);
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
    const auto &table = descriptor == "style" ? catalogue.styles : catalogue.properties;
    const auto key = object[descriptor].try_str();
    const auto found = key ? table.find(*key) : table.end();
    if (found == table.end()) {
        return loia::Unexpected(invalid_error(loia::format("{}.{}: unknown descriptor; expected a catalogue entry", at, descriptor)));
    }
    return value(object["value"], found->second, loia::format("{}.value", at));
}

} // namespace music::api::detail
