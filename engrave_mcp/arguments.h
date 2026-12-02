#pragma once

#include <base/array.h>
#include <base/json_reflect.h>
#include <base/str_view.h>
#include <base/string.h>
#include <base/utility.h>
#include <base/vec.h>

#include "api_json_internal.h"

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
    static constexpr base::StrView default_template_id = "Treble_Clef";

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
    QueryMode mode{};
    base::JsonNullable<QueryFilterWire> query{};
    base::JsonNullable<QueryTargetWire> target{};
    base::JsonNullable<base::Vec<WireText<4096>>> props{};
    base::JsonNullable<engrave::ElementId> excerpt{};
};

struct ScoreReadMusicArgs {
    static constexpr i32 default_count = 4;

    base::String document{};
    base::JsonNullable<WireRevision> expected_revision{};
    base::JsonNullable<engrave::ElementId> excerpt{};
    i32 measure = 1;
    base::JsonNullable<i32> count{};
    base::Vec<WireInt<1, k_max_i32>> staves{};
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
    RuntimeScope scope = RuntimeScope::OVERVIEW;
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
struct JsonCodec<music::api::detail::args_wire::QueryMode> : music::api::detail::WireEnumCodec<music::api::detail::args_wire::QueryMode> {};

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
struct JsonCodec<music::api::detail::args_wire::RuntimeScope>
    : music::api::detail::WireEnumCodec<music::api::detail::args_wire::RuntimeScope> {};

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
            err.code = JsonErrorCode::ConstraintViolated;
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
                    json_field(&T::measure, json_default, json_range(1, music::api::detail::k_max_i32)),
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
    static constexpr auto fields =
        json_fields(json_field(&T::scope, json_default), json_field(&T::query, music::api::detail::non_null_field, json_max_chars(4096)),
                    json_field(&T::type, music::api::detail::non_null_field, json_max_chars(4096)),
                    json_field(&T::op, music::api::detail::non_null_field, json_max_chars(4096)));

    static bool validate(const T &v, JsonDecodeError &err) {
        const bool is_type = v.scope == S::TYPE;
        if (v.type.has_value() != is_type) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("type");
            err.detail.assign("invalid selector; expected type only with scope type");
            return false;
        }
        if (v.op.has_value() && v.scope != S::OPS) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("op");
            err.detail.assign("invalid selector; expected scope ops");
            return false;
        }
        if (v.query.has_value() && v.scope != S::INSTRUMENTS) {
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

Result<args_wire::ScoreOpenArgs> decode_score_open(const Json &j);
Result<args_wire::ScoreCreateArgs> decode_score_create(const Json &j);
Result<args_wire::ScoreCloseArgs> decode_score_close(const Json &j);
Result<args_wire::ScoreOutlineArgs> decode_score_outline(const Json &j);
Result<args_wire::ScoreQueryArgs> decode_score_query(const Json &j);
Result<args_wire::ScoreReadMusicArgs> decode_score_read_music(const Json &j);
Result<args_wire::ScoreEditArgs> decode_score_edit(const Json &j);
Result<args_wire::RuntimeInfoArgs> decode_runtime_info(const Json &j);
Result<args_wire::CheckpointArgs> decode_checkpoint(const Json &j);
Result<args_wire::ScoreWritePhraseArgs> decode_score_write_phrase(const Json &j);
Result<args_wire::RuntimeConfigureArgs> decode_runtime_configure(const Json &j);

} // namespace music::api::detail
