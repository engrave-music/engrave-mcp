#include <cassert>
#include <cstdint>

#include <base/algo.h>
#include <base/array.h>
#include <base/fmt.h>
#include <base/json_reflect.h>
#include <base/span.h>
#include <base/str_view.h>
#include <base/string.h>
#include <base/utility.h>
#include <base/vec.h>

#include "api_json_internal.h"
#include "utf8_text.h"

namespace music::api::detail::args_wire {

enum class QueryMode : u8 { ELEMENTS, PROPERTIES, PAGE_COUNT, AUDIO_TRACKS };
enum class RuntimeScope : u8 { OVERVIEW, TEMPLATES, INSTRUMENTS, TYPES, TYPE, STYLES, OPS };

struct ScoreOpenArgs {
    base::JsonNullable<base::String> path{};
    base::JsonNullable<base::String> data{};
    base::JsonNullable<engrave::Format> format{};
    base::JsonNullable<base::String> filename_hint{};
    bool strict_ids = false;
};

struct ScoreCreateArgs {
    base::JsonNullable<base::String> template_id{};
    base::JsonNullable<base::String> template_path{};
    base::String title{};
    base::String subtitle{};
    base::String composer{};
    base::String lyricist{};
};

struct ScoreCloseArgs {
    base::String document{};
};

struct ScoreOutlineArgs {
    base::String document{};
    base::JsonNullable<WireRevision> expected_revision{};
    base::JsonNullable<engrave::ElementId> excerpt{};
};

struct ScoreQueryArgs {
    base::String document{};
    base::JsonNullable<WireRevision> expected_revision{};
    QueryMode mode = QueryMode::ELEMENTS;
    base::JsonNullable<QueryFilterWire> query{};
    base::JsonNullable<QueryTargetWire> target{};
    base::JsonNullable<base::Vec<WireText<4096>>> props{};
    base::JsonNullable<engrave::ElementId> excerpt{};
};

struct ScoreReadMusicArgs {
    base::String document{};
    base::JsonNullable<WireRevision> expected_revision{};
    base::JsonNullable<engrave::ElementId> excerpt{};
    base::JsonNullable<i32> measure{};
    base::JsonNullable<i32> count{};
    base::Vec<WireInt<1, INT32_MAX>> staves{};
    base::Vec<WireInt<1, 4>> voices{};
    bool include_ids = false;
};

struct ScoreEditArgs {
    base::String document{};
    base::JsonNullable<WireRevision> expected_revision{};
    base::JsonNullable<engrave::ElementId> excerpt{};
    bool atomic = true;
    bool detail = false;
    base::Vec<Json> ops{};
};

struct RuntimeInfoArgs {
    base::JsonNullable<RuntimeScope> scope{};
    base::JsonNullable<base::String> query{};
    base::JsonNullable<base::String> type{};
    base::JsonNullable<base::String> op{};
};

struct CheckpointArgs {
    base::String document{};
    base::JsonNullable<WireRevision> expected_revision{};
    base::String name{};
};

struct ScoreWritePhraseArgs {
    base::String document{};
    base::JsonNullable<WireRevision> expected_revision{};
    base::JsonNullable<engrave::ElementId> excerpt{};
    base::Vec<Json> lanes{};
};

struct RuntimeConfigureArgs {
    base::JsonNullable<WireFilename> add_font{};
    base::JsonNullable<base::Vec<WireFilename>> soundfonts{};
};

} // namespace music::api::detail::args_wire

namespace base {

template <>
struct JsonEnum<music::api::detail::args_wire::QueryMode> {
    using M = music::api::detail::args_wire::QueryMode;
    static constexpr Array<Pair<StrView, M>, 4> table{{
        {"elements", M::ELEMENTS},
        {"properties", M::PROPERTIES},
        {"page_count", M::PAGE_COUNT},
        {"audio_tracks", M::AUDIO_TRACKS},
    }};
};

template <>
struct JsonEnum<music::api::detail::args_wire::RuntimeScope> {
    using S = music::api::detail::args_wire::RuntimeScope;
    static constexpr Array<Pair<StrView, S>, 7> table{{
        {"overview", S::OVERVIEW},
        {"templates", S::TEMPLATES},
        {"instruments", S::INSTRUMENTS},
        {"types", S::TYPES},
        {"type", S::TYPE},
        {"styles", S::STYLES},
        {"ops", S::OPS},
    }};
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreOpenArgs> {
    using T = music::api::detail::args_wire::ScoreOpenArgs;
    static constexpr auto fields =
        json_fields(json_field(&T::path, music::api::detail::non_null_field, music::api::detail::filename_check),
                    json_field(&T::data, music::api::detail::non_null_field, json_max_chars(11184812)),
                    json_field(&T::format, music::api::detail::non_null_field),
                    json_field(&T::filename_hint, music::api::detail::non_null_field, music::api::detail::filename_check),
                    json_field(&T::strict_ids, json_default));

    static bool validate(const T &v, JsonDecodeError &err) {
        if (v.path.has_value() == v.data.has_value()) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("path");
            err.detail.assign("ambiguous source; expected exactly one of path or data");
            return false;
        }
        return true;
    }
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreCreateArgs> {
    using T = music::api::detail::args_wire::ScoreCreateArgs;
    static constexpr auto fields =
        json_fields(json_field(&T::template_id, music::api::detail::non_null_field, json_max_chars(4096)),
                    json_field(&T::template_path, music::api::detail::non_null_field, music::api::detail::filename_check),
                    json_field(&T::title, json_default, json_max_chars(4096), music::api::detail::xml_text_check),
                    json_field(&T::subtitle, json_default, json_max_chars(4096), music::api::detail::xml_text_check),
                    json_field(&T::composer, json_default, json_max_chars(4096), music::api::detail::xml_text_check),
                    json_field(&T::lyricist, json_default, json_max_chars(4096), music::api::detail::xml_text_check));

    static bool validate(const T &v, JsonDecodeError &err) {
        if (v.template_id.has_value() && v.template_path.has_value()) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("template_path");
            err.detail.assign("conflicting template; expected only one template selector");
            return false;
        }
        return true;
    }
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreCloseArgs> {
    using T = music::api::detail::args_wire::ScoreCloseArgs;
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(128)));
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreOutlineArgs> {
    using T = music::api::detail::args_wire::ScoreOutlineArgs;
    static constexpr auto fields =
        json_fields(json_field(&T::document, json_max_chars(128)), json_field(&T::expected_revision, music::api::detail::non_null_field),
                    json_field(&T::excerpt, music::api::detail::non_null_field));
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreQueryArgs> {
    using T = music::api::detail::args_wire::ScoreQueryArgs;
    using M = music::api::detail::args_wire::QueryMode;
    static constexpr auto fields =
        json_fields(json_field(&T::document, json_max_chars(128)), json_field(&T::expected_revision, music::api::detail::non_null_field),
                    json_field(&T::query, music::api::detail::non_null_field), json_field(&T::target, music::api::detail::non_null_field),
                    json_field(&T::props, music::api::detail::non_null_field), json_field(&T::excerpt, music::api::detail::non_null_field));

    static bool validate(const T &v, JsonDecodeError &err) {
        if (v.mode == M::PROPERTIES && !v.target.has_value()) {
            err.code = JsonErrorCode::MissingKey;
            err.path.assign("target");
            err.detail.assign("missing field; expected an EID or address");
            return false;
        }
        auto reject_for_mode = [&](StrView key) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign(key);
            err.detail.assign("invalid for mode");
            return false;
        };
        if (v.props.has_value() && v.mode != M::PROPERTIES) return reject_for_mode("props");
        if (v.target.has_value() && v.mode != M::PROPERTIES) return reject_for_mode("target");
        if (v.query.has_value() && v.mode != M::ELEMENTS) return reject_for_mode("query");
        if (v.excerpt.has_value() && v.mode == M::PROPERTIES) return reject_for_mode("excerpt");
        if (v.mode == M::ELEMENTS && v.excerpt.has_value() && v.query.has_value() && v.query.value().excerpt.has_value() &&
            v.excerpt.value() != v.query.value().excerpt.value()) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("excerpt");
            err.detail.assign("conflicting score selectors; expected matching excerpt IDs");
            return false;
        }
        return true;
    }
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreReadMusicArgs> {
    using T = music::api::detail::args_wire::ScoreReadMusicArgs;
    static constexpr auto fields =
        json_fields(json_field(&T::document, json_max_chars(128)), json_field(&T::expected_revision, music::api::detail::non_null_field),
                    json_field(&T::excerpt, music::api::detail::non_null_field),
                    json_field(&T::measure, music::api::detail::non_null_field, json_range(1, INT32_MAX)),
                    json_field(&T::count, music::api::detail::non_null_field, json_range(1, 128)), json_field(&T::staves, json_default),
                    json_field(&T::voices, json_default), json_field(&T::include_ids, json_default));
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreEditArgs> {
    using T = music::api::detail::args_wire::ScoreEditArgs;
    static constexpr auto fields =
        json_fields(json_field(&T::document, json_max_chars(128)), json_field(&T::expected_revision, music::api::detail::non_null_field),
                    json_field(&T::excerpt, music::api::detail::non_null_field), json_field(&T::atomic, json_default),
                    json_field(&T::detail, json_default));
};

template <>
struct JsonMeta<music::api::detail::args_wire::RuntimeInfoArgs> {
    using T = music::api::detail::args_wire::RuntimeInfoArgs;
    using S = music::api::detail::args_wire::RuntimeScope;
    static constexpr auto fields = json_fields(json_field(&T::scope, music::api::detail::non_null_field),
                                               json_field(&T::query, music::api::detail::non_null_field, json_max_chars(4096)),
                                               json_field(&T::type, music::api::detail::non_null_field, json_max_chars(4096)),
                                               json_field(&T::op, music::api::detail::non_null_field, json_max_chars(4096)));

    static bool validate(const T &v, JsonDecodeError &err) {
        const bool is_type = v.scope.has_value() && v.scope.value() == S::TYPE;
        if (v.type.has_value() != is_type) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("type");
            err.detail.assign("invalid selector; expected type only with scope type");
            return false;
        }
        if (v.op.has_value() && (!v.scope.has_value() || v.scope.value() != S::OPS)) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("op");
            err.detail.assign("invalid selector; expected scope ops");
            return false;
        }
        if (v.query.has_value() && (!v.scope.has_value() || v.scope.value() != S::INSTRUMENTS)) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("query");
            err.detail.assign("invalid selector; expected scope instruments");
            return false;
        }
        return true;
    }
};

template <>
struct JsonMeta<music::api::detail::args_wire::CheckpointArgs> {
    using T = music::api::detail::args_wire::CheckpointArgs;
    static constexpr auto fields =
        json_fields(json_field(&T::document, json_max_chars(128)), json_field(&T::expected_revision, music::api::detail::non_null_field),
                    json_field(&T::name, json_max_chars(4096)));
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreWritePhraseArgs> {
    using T = music::api::detail::args_wire::ScoreWritePhraseArgs;
    static constexpr auto fields =
        json_fields(json_field(&T::document, json_max_chars(128)), json_field(&T::expected_revision, music::api::detail::non_null_field),
                    json_field(&T::excerpt, music::api::detail::non_null_field));
};

template <>
struct JsonMeta<music::api::detail::args_wire::RuntimeConfigureArgs> {
    using T = music::api::detail::args_wire::RuntimeConfigureArgs;
    static constexpr auto fields = json_fields(json_field(&T::add_font, music::api::detail::non_null_field),
                                               json_field(&T::soundfonts, music::api::detail::non_null_field));

    static bool validate(const T &v, JsonDecodeError &err) {
        if (v.add_font.is_absent() && v.soundfonts.is_absent()) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("add_font");
            err.detail.assign("empty configuration; expected add_font or soundfonts");
            return false;
        }
        return true;
    }
};

} // namespace base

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
    if (j.is_number()) return integer<1, INT32_MAX>(j, p);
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

Result<void> validate_arguments(View name, JsonRef j) {
    using namespace args_wire;
    if (name == "score_open") return check_as<ScoreOpenArgs>(j);
    if (name == "score_create") return check_as<ScoreCreateArgs>(j);
    if (name == "score_close") return check_as<ScoreCloseArgs>(j);
    if (name == "score_outline") return check_as<ScoreOutlineArgs>(j);
    if (name == "score_query") return check_as<ScoreQueryArgs>(j);
    if (name == "score_read_music") return check_as<ScoreReadMusicArgs>(j);
    if (name == "score_edit") return check_as<ScoreEditArgs>(j);
    if (name == "score_export") return check_as<ScoreExportWire>(j);
    if (name == "runtime_info") return check_as<RuntimeInfoArgs>(j);
    if (name == "checkpoint" || name == "restore_checkpoint" || name == "drop_checkpoint") return check_as<CheckpointArgs>(j);
    if (name == "score_write_phrase") return check_as<ScoreWritePhraseArgs>(j);
    if (name == "runtime_configure") return check_as<RuntimeConfigureArgs>(j);
    assert(false);
    base::unreachable();
}
} // namespace

Result<void> validate_tool(base::StrView name, const Json &j) { return validate_arguments(name, JsonRef(j)); }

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
