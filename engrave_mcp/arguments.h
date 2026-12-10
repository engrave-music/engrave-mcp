#pragma once

#include <loia/array.h>
#include <loia/json_meta.h>
#include <loia/optional.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/utility.h>
#include <loia/vec.h>

#include "api_json_internal.h"

namespace music::api::detail::args_wire {

enum class QueryMode : u8 { ELEMENTS, PROPERTIES, PAGE_COUNT, AUDIO_TRACKS };
enum class RuntimeScope : u8 { OVERVIEW, TEMPLATES, INSTRUMENTS, TYPES, TYPE, STYLES, OPS };

struct ScoreOpenArgs {
    loia::Optional<loia::String> path{};
    loia::Optional<loia::String> data{};
    loia::Optional<engrave::Format> format{};
    loia::Optional<loia::String> filename_hint{};
    bool strict_ids = false;
};

struct ScoreCreateArgs {
    static constexpr loia::StrView default_template_id = "Treble_Clef";

    loia::Optional<loia::String> template_id{};
    loia::Optional<loia::String> template_path{};
    loia::String title{};
    loia::String subtitle{};
    loia::String composer{};
    loia::String lyricist{};
};

struct ScoreCloseArgs {
    loia::String document{};
};

struct ScoreOutlineArgs {
    loia::String document{};
    loia::Optional<WireRevision> expected_revision{};
    loia::Optional<engrave::ElementId> excerpt{};
};

struct ScoreQueryArgs {
    loia::String document{};
    loia::Optional<WireRevision> expected_revision{};
    QueryMode mode{};
    loia::Optional<QueryFilterWire> query{};
    loia::Optional<QueryTargetWire> target{};
    loia::Optional<loia::Vec<WireText<text_max_chars>>> props{};
    loia::Optional<engrave::ElementId> excerpt{};
};

struct ScoreReadMusicArgs {
    static constexpr i32 default_count = 4;

    loia::String document{};
    loia::Optional<WireRevision> expected_revision{};
    loia::Optional<engrave::ElementId> excerpt{};
    i32 measure = 1;
    loia::Optional<i32> count{};
    loia::Vec<WireInt<1, max_i32>> staves{};
    loia::Vec<WireInt<1, max_voices>> voices{};
    bool include_ids = false;
};

struct ScoreEditArgs {
    loia::String document{};
    loia::Optional<WireRevision> expected_revision{};
    loia::Optional<engrave::ElementId> excerpt{};
    bool atomic = true;
    bool detail = false;
    loia::Vec<Json> ops{};
};

struct RuntimeInfoArgs {
    RuntimeScope scope = RuntimeScope::OVERVIEW;
    loia::Optional<loia::String> query{};
    loia::Optional<loia::String> type{};
    loia::Optional<loia::String> op{};
};

struct CheckpointArgs {
    loia::String document{};
    loia::Optional<WireRevision> expected_revision{};
    loia::String name{};
};

struct ScoreWritePhraseArgs {
    loia::String document{};
    loia::Optional<WireRevision> expected_revision{};
    loia::Optional<engrave::ElementId> excerpt{};
    loia::Vec<Json> lanes{};
};

enum class PitchModeWire : u8 { CONCERT, WRITTEN };

// One score_write_phrase lane. The bar is checked against the score's outline after decoding.
struct PhraseLaneWire {
    i32 measure = 0;
    loia::Optional<engrave::Fraction> offset{};
    loia::Optional<i32> staff{};
    loia::Optional<i32> voice{};
    PitchModeWire pitch_mode = PitchModeWire::CONCERT;
    loia::String content{};
};

struct RuntimeConfigureArgs {
    loia::Optional<WireFilename> add_font{};
    loia::Optional<loia::Vec<WireFilename>> soundfonts{};
};

} // namespace music::api::detail::args_wire

namespace loia {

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
struct JsonEnum<music::api::detail::args_wire::PitchModeWire> {
    using P = music::api::detail::args_wire::PitchModeWire;
    static constexpr Array<Pair<StrView, P>, 2> table{{
        {"concert", P::CONCERT},
        {"written", P::WRITTEN},
    }};
};

template <>
struct JsonCodec<music::api::detail::args_wire::PitchModeWire>
    : music::api::detail::WireEnumCodec<music::api::detail::args_wire::PitchModeWire> {};

template <>
struct JsonMeta<music::api::detail::args_wire::PhraseLaneWire> {
    using T = music::api::detail::args_wire::PhraseLaneWire;
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields =
        json_fields(json_field(&T::measure, json_range(1, music::max_i32)), json_field(&T::staff, json_range(1, music::max_i32)),
                    json_field(&T::voice, json_range(1, music::api::max_voices)), json_field(&T::pitch_mode, json_default),
                    json_field(&T::content, json_max_chars(music::api::long_text_max_chars)));
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreOpenArgs> {
    using T = music::api::detail::args_wire::ScoreOpenArgs;
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields = json_fields(
        json_field(&T::path, music::api::detail::filename_check), json_field(&T::data, json_max_chars(music::api::base64_max_chars)),
        json_field(&T::filename_hint, music::api::detail::filename_check), json_field(&T::strict_ids, json_default));

    static inline bool validate(const T &v, JsonDecodeError &err) {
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
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields =
        json_fields(json_field(&T::template_id, json_max_chars(music::api::text_max_chars)),
                    json_field(&T::template_path, music::api::detail::filename_check),
                    json_field(&T::title, json_default, json_max_chars(music::api::text_max_chars), music::api::detail::xml_text_check),
                    json_field(&T::subtitle, json_default, json_max_chars(music::api::text_max_chars), music::api::detail::xml_text_check),
                    json_field(&T::composer, json_default, json_max_chars(music::api::text_max_chars), music::api::detail::xml_text_check),
                    json_field(&T::lyricist, json_default, json_max_chars(music::api::text_max_chars), music::api::detail::xml_text_check));

    static inline bool validate(const T &v, JsonDecodeError &err) {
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
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)));
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreOutlineArgs> {
    using T = music::api::detail::args_wire::ScoreOutlineArgs;
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)));
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreQueryArgs> {
    using T = music::api::detail::args_wire::ScoreQueryArgs;
    using M = music::api::detail::args_wire::QueryMode;
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)));

    static inline bool validate(const T &v, JsonDecodeError &err) {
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
        if (v.mode == M::ELEMENTS && v.excerpt.has_value() && v.query.has_value() && v.query->excerpt.has_value() &&
            *v.excerpt != *v.query->excerpt) {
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
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields =
        json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)),
                    json_field(&T::measure, json_default, json_range(1, music::max_i32)),
                    json_field(&T::count, json_range(1, music::api::window_max_measures)), json_field(&T::staves, json_default),
                    json_field(&T::voices, json_default), json_field(&T::include_ids, json_default));
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreEditArgs> {
    using T = music::api::detail::args_wire::ScoreEditArgs;
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)),
                                               json_field(&T::atomic, json_default), json_field(&T::detail, json_default));
};

template <>
struct JsonMeta<music::api::detail::args_wire::RuntimeInfoArgs> {
    using T = music::api::detail::args_wire::RuntimeInfoArgs;
    using S = music::api::detail::args_wire::RuntimeScope;
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields = json_fields(
        json_field(&T::scope, json_default), json_field(&T::query, json_max_chars(music::api::text_max_chars)),
        json_field(&T::type, json_max_chars(music::api::text_max_chars)), json_field(&T::op, json_max_chars(music::api::text_max_chars)));

    static inline bool validate(const T &v, JsonDecodeError &err) {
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
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)),
                                               json_field(&T::name, json_max_chars(music::api::text_max_chars)));
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreWritePhraseArgs> {
    using T = music::api::detail::args_wire::ScoreWritePhraseArgs;
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)));
};

template <>
struct JsonMeta<music::api::detail::args_wire::RuntimeConfigureArgs> {
    using T = music::api::detail::args_wire::RuntimeConfigureArgs;
    static constexpr auto null_policy = JsonNullPolicy::Reject;

    static inline bool validate(const T &v, JsonDecodeError &err) {
        if (!v.add_font.has_value() && !v.soundfonts.has_value()) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("add_font");
            err.detail.assign("empty configuration; expected add_font or soundfonts");
            return false;
        }
        return true;
    }
};

} // namespace loia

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
Result<args_wire::PhraseLaneWire> decode_phrase_lane(const Json &j, loia::StrView path);

} // namespace music::api::detail
