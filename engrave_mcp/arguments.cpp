#include "arguments.h"

#include <cassert>

#include <base/algo.h>
#include <base/array.h>
#include <base/fmt.h>
#include <base/json_reflect.h>
#include <base/span.h>
#include <base/str_view.h>
#include <base/string.h>
#include <base/utility.h>

namespace music::api::detail {
namespace {
using View = base::StrView;
using Check = Result<void> (*)(JsonRef, const base::String &);

struct OpField {
    View name;
    Check check;
    bool required = false;
};

template <class T>
Result<T> decode_args(const Json &j) {
    auto parsed = base::from_json_dom<T>(JsonRef(j));
    if (!parsed) return base::Unexpected(decode_error(parsed.error()));
    return base::move(*parsed);
}

template <class T>
Result<void> check_as(JsonRef j, View prefix = {}) {
    auto parsed = base::from_json_dom<T>(j);
    if (!parsed) return base::Unexpected(decode_error(parsed.error(), prefix));
    return {};
}

Result<void> fail(const base::String &p, View why, View expected) {
    auto message = base::format("{}: {}; expected {}", p.empty() ? View("arguments") : p.view(), why, expected);
    // Unknown field names may contain NUL. Preserve the original diagnostic prefix.
    if (const usize nul = message.find('\0'); nul != base::String::npos) message.resize(nul);
    return base::Unexpected(invalid_error(base::move(message)));
}

base::String child(const base::String &p, View key) { return p.empty() ? base::String(key) : p + "." + key; }

template <Check Item>
Result<void> list(JsonRef j, const base::String &p) {
    if (!j.is_array()) return fail(p, "wrong type", "an array");
    const auto elems = j.elements();
    for (usize i = 0; i < elems.size(); ++i) {
        if (auto checked = Item(JsonRef(elems[i]), base::format("{}[{}]", p, i)); !checked) return checked;
    }
    return {};
}

template <usize Max>
Result<void> text(JsonRef j, const base::String &p) {
    return check_as<WireText<Max>>(j, p.view());
}

template <i32 Min, i32 Max>
Result<void> integer(JsonRef j, const base::String &p) {
    return check_as<WireInt<Min, Max>>(j, p.view());
}

Result<void> boolean(JsonRef j, const base::String &p) {
    if (!j.is_bool()) return fail(p, "wrong type", "true or false");
    return {};
}

Result<void> any(JsonRef, const base::String &) { return {}; }

Result<void> check_eid(JsonRef j, const base::String &p) { return check_as<engrave::ElementId>(j, p.view()); }

Result<void> check_fraction(JsonRef j, const base::String &p) { return check_as<engrave::Fraction>(j, p.view()); }

Result<void> check_edit_address(JsonRef j, const base::String &p) {
    if (j["kind"].try_str() != base::Optional<View>("segment")) return fail(child(p, "kind"), "address not editable", "segment");
    return check_as<SegmentAddressWire>(j, p.view());
}

Result<void> check_pos(JsonRef j, const base::String &p) {
    if (!j.is_object()) return fail(p, "wrong type", "a compact position or segment address");
    if (!j.contains("kind")) return check_as<RelativePositionWire>(j, p.view());
    return check_edit_address(j, p);
}

Result<void> check_op_ref(JsonRef j, const base::String &p) { return check_as<OpRefWire>(j, p.view()); }

Result<void> check_edit_ref(JsonRef j, const base::String &p) {
    if (j.is_string()) return check_eid(j, p);
    if (j.is_object() && j.contains("kind")) return check_edit_address(j, p);
    return check_op_ref(j, p);
}

Result<void> check_ordinal(JsonRef j, const base::String &p) {
    if (j.is_number()) return integer<1, k_max_i32>(j, p);
    if (j.is_object() && j.contains("kind")) return fail(p, "address not accepted", "a 1-based number, EID or {from_op,item}");
    return check_edit_ref(j, p);
}

Result<void> check_anchor(JsonRef j, const base::String &p) {
    if (j.is_object() && !j.contains("kind") && !j.contains("from_op")) return check_as<RelativePositionWire>(j, p.view());
    return check_edit_ref(j, p);
}

Result<void> check_grace(JsonRef j, const base::String &p) {
    const auto s = j.try_str();
    if (!s || !grace_kind(*s)) return fail(p, "invalid choice", "a listed grace kind");
    return {};
}

Result<void> check_midinote(JsonRef j, const base::String &p) { return check_as<MidiNoteWire>(j, p.view()); }

Result<void> check_prop(JsonRef j, const base::String &p) { return check_as<NamedPropWire>(j, p.view()); }

Check op_field_check(OpFieldKind kind) {
    switch (kind) {
        case OpFieldKind::EDIT_REF:
        case OpFieldKind::PART_REF: return check_edit_ref;
        case OpFieldKind::MEASURE_REF:
        case OpFieldKind::STAFF_REF: return check_ordinal;
        case OpFieldKind::ANCHOR: return check_anchor;
        case OpFieldKind::AT_POS:
        case OpFieldKind::ENTRY_AT_POS: return check_pos;
        case OpFieldKind::SCORE_EXCERPT: return check_eid;
        case OpFieldKind::FRACTION:
        case OpFieldKind::TIME_SIG: return check_fraction;
        case OpFieldKind::TEXT:
        case OpFieldKind::LAYOUT_KIND:
        case OpFieldKind::MEASURE_KIND: return text<4096>;
        case OpFieldKind::XML_LONG_TEXT: return text<65536>;
        case OpFieldKind::GRACE_KIND: return check_grace;
        case OpFieldKind::BOOL: return boolean;
        case OpFieldKind::KEY_INT: return integer<-7, 7>;
        case OpFieldKind::PITCH_INT: return integer<0, 127>;
        case OpFieldKind::TPC_INT: return integer<-8, 40>;
        case OpFieldKind::INT_1_1024: return integer<1, 1024>;
        case OpFieldKind::INT_2_1024: return integer<2, 1024>;
        case OpFieldKind::PITCH_LIST: return list<check_midinote>;
        case OpFieldKind::DRUM_KEY_LIST: return list<integer<0, 127>>;
        case OpFieldKind::PART_REF_LIST: return list<check_edit_ref>;
        case OpFieldKind::INT_1_1024_LIST: return list<integer<1, 1024>>;
        case OpFieldKind::PROP_VALUE:
        case OpFieldKind::STYLE_VALUE: return any;
        case OpFieldKind::NAMED_PROPS: return list<check_prop>;
    }
    assert(false);
    base::unreachable();
}
} // namespace

Result<args_wire::ScoreOpenArgs> decode_score_open(const Json &j) { return decode_args<args_wire::ScoreOpenArgs>(j); }

Result<args_wire::ScoreCreateArgs> decode_score_create(const Json &j) { return decode_args<args_wire::ScoreCreateArgs>(j); }

Result<args_wire::ScoreCloseArgs> decode_score_close(const Json &j) { return decode_args<args_wire::ScoreCloseArgs>(j); }

Result<args_wire::ScoreOutlineArgs> decode_score_outline(const Json &j) { return decode_args<args_wire::ScoreOutlineArgs>(j); }

Result<args_wire::ScoreQueryArgs> decode_score_query(const Json &j) { return decode_args<args_wire::ScoreQueryArgs>(j); }

Result<args_wire::ScoreReadMusicArgs> decode_score_read_music(const Json &j) { return decode_args<args_wire::ScoreReadMusicArgs>(j); }

Result<args_wire::ScoreEditArgs> decode_score_edit(const Json &j) { return decode_args<args_wire::ScoreEditArgs>(j); }

Result<args_wire::RuntimeInfoArgs> decode_runtime_info(const Json &j) { return decode_args<args_wire::RuntimeInfoArgs>(j); }

Result<args_wire::CheckpointArgs> decode_checkpoint(const Json &j) { return decode_args<args_wire::CheckpointArgs>(j); }

Result<args_wire::ScoreWritePhraseArgs> decode_score_write_phrase(const Json &j) { return decode_args<args_wire::ScoreWritePhraseArgs>(j); }

Result<args_wire::RuntimeConfigureArgs> decode_runtime_configure(const Json &j) { return decode_args<args_wire::RuntimeConfigureArgs>(j); }

Result<void> validate_op(const Json &j, usize index) {
    const auto path = base::format("ops[{}]", index);
    if (!j.is_object() || !j.contains("op")) return fail(path + ".op", "missing operation", "an operation name");
    const auto name = j["op"].try_str();
    if (!name) return fail(path + ".op", "unknown operation", "a runtime_info ops entry");
    const OpSpec *spec = find_op_spec(*name);
    if (!spec) return fail(path + ".op", "unknown operation", "a runtime_info ops entry");
    constexpr usize max_fields = max_op_fields() + 1;
    base::Array<OpField, max_fields> fields{};
    fields[0] = {"op", text<4096>, true};
    for (usize i = 0; i < spec->fields.size(); ++i) {
        const auto &f = spec->fields[i];
        fields[i + 1] = {f.name, op_field_check(f.kind), f.required};
    }
    const base::Span<const OpField> field_span(fields.data(), spec->fields.size() + 1);
    for (const auto &field : field_span) {
        if (field.required && !j.contains(field.name)) return fail(child(path, field.name), "missing field", "a value");
    }
    for (const auto &[key, v] : j.members()) {
        const View key_view = key.view();
        const auto *it = base::find_if(field_span.begin(), field_span.end(), [&](const OpField &f) { return f.name == key_view; });
        if (it == field_span.end()) return fail(child(path, key_view), "unknown field", "a supported parameter");
        if (auto checked = it->check(JsonRef(v), child(path, key_view)); !checked) return checked;
    }
    return {};
}
} // namespace music::api::detail
