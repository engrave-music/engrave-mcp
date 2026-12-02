#pragma once

#include <variant>

#include <base/algo.h>
#include <base/array.h>
#include <base/fmt.h>
#include <base/json_reflect.h>
#include <base/optional.h>
#include <base/span.h>
#include <base/str_view.h>
#include <base/string.h>
#include <base/utility.h>
#include <base/vec.h>

#include "api_json.h"
#include "types.h"
#include "utf8_text.h"

namespace music::api::detail {

inline constexpr i32 k_max_i32 = 2147483647;

inline HostError invalid_error(base::String message) { return HostError{"InvalidArgument", base::move(message)}; }

inline base::StrView decode_error_detail(const base::JsonDecodeError &err) noexcept {
    using base::JsonErrorCode;
    switch (err.code) {
        case JsonErrorCode::ExpectedNull: return "wrong type; expected null";
        case JsonErrorCode::ExpectedBool: return "wrong type; expected true or false";
        case JsonErrorCode::ExpectedNumber: return "wrong type; expected a number";
        case JsonErrorCode::ExpectedInt: return "wrong type; expected an integer";
        case JsonErrorCode::ExpectedString: return "wrong type; expected a string";
        case JsonErrorCode::ExpectedArray: return "wrong type; expected an array";
        case JsonErrorCode::ExpectedObject: return "wrong type; expected an object";
        case JsonErrorCode::NumberOutOfRange: return "out of range; expected a representable number";
        case JsonErrorCode::MissingKey: return "missing field; expected a value";
        case JsonErrorCode::UnknownKey: return "unknown field; expected a supported parameter";
        case JsonErrorCode::DuplicateKey: return "duplicate field; expected unique keys";
        case JsonErrorCode::InvalidUtf8: return "invalid UTF-8; expected valid UTF-8 text";
        case JsonErrorCode::ConstraintViolated: return err.detail.empty() ? base::StrView("invalid value") : err.detail.view();
        default: return err.detail.empty() ? base::json_error_code_name(err.code) : err.detail.view();
    }
}

inline HostError decode_error(const base::JsonDecodeError &err, base::StrView prefix = {}) {
    base::String full_path;
    if (prefix.empty() && err.path.empty()) {
        full_path.assign("arguments");
    } else if (prefix.empty()) {
        full_path = err.path;
    } else if (err.path.empty()) {
        full_path.assign(prefix);
    } else if (err.path.starts_with("[")) {
        full_path = base::format("{}{}", prefix, err.path);
    } else {
        full_path = base::format("{}.{}", prefix, err.path);
    }
    auto message = base::format("{}: {}", full_path, decode_error_detail(err));
    // Unknown field names may contain NUL. Preserve the original diagnostic prefix.
    if (const usize nul = message.find('\0'); nul != base::String::npos) message.resize(nul);
    return invalid_error(base::move(message));
}

template <class E>
struct WireEnumCodec {
    static constexpr auto json_kind_mask = base::JsonKindMask::String;

    static bool read(base::JsonReader &r, E &out, base::JsonDecodeError &err) {
        base::StrView s{};
        base::String scratch;
        if (!r.read_string_view(s, scratch)) {
            const auto &re = r.error();
            err.code = re ? re.code : base::JsonErrorCode::ExpectedString;
            err.offset = re ? re.offset : r.offset();
            err.detail.assign(re ? re.detail : base::StrView("expected string"));
            return false;
        }
        for (const auto &[name, value] : base::JsonEnum<E>::table) {
            if (name == s) {
                out = value;
                return true;
            }
        }
        err.code = base::JsonErrorCode::ConstraintViolated;
        err.offset = r.offset();
        err.detail.assign("invalid choice; expected a listed token");
        return false;
    }

    static bool read_dom(base::JsonRef ref, E &out, base::JsonDecodeError &err) {
        const auto s = ref.try_str();
        if (!s) {
            err.code = base::JsonErrorCode::ExpectedString;
            err.detail.assign("expected string");
            return false;
        }
        for (const auto &[name, value] : base::JsonEnum<E>::table) {
            if (name == *s) {
                out = value;
                return true;
            }
        }
        err.code = base::JsonErrorCode::ConstraintViolated;
        err.detail.assign("invalid choice; expected a listed token");
        return false;
    }

    static void write(base::JsonWriter &w, E val) {
        for (const auto &[name, value] : base::JsonEnum<E>::table) {
            if (value == val) {
                w.write_string(name);
                return;
            }
        }
        w.write_null();
    }

    static Json write_dom(E val) {
        for (const auto &[name, value] : base::JsonEnum<E>::table) {
            if (value == val) return Json(name);
        }
        return Json(nullptr);
    }
};

// Engine indices are 0-based with -1 for "none"; the wire is 1-based with null for "none". Widened so k_max_i32 + 1 cannot overflow.
inline Json one_based(i64 index) { return index >= 0 ? Json(index + 1) : Json(nullptr); }

inline base::Optional<i64> one_based_opt(i64 index) noexcept { return index >= 0 ? base::Optional<i64>(index + 1) : base::nullopt; }

Result<void> validate_op(const Json &value, usize index);
Result<engrave::Batch> decode_batch(base::Span<const Json> ops, const ValueCatalogue &catalogue = {});

// Text persisted to MSCX/MusicXML must satisfy XML 1.0 character rules.
inline Result<void> validate_xml_text(base::StrView value) {
    for (unsigned char c : value) {
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') {
            return base::Unexpected(invalid_error("text contains a character forbidden by XML 1.0"));
        }
    }
    if (value.find("\xef\xbf\xbe") != base::StrView::npos || value.find("\xef\xbf\xbf") != base::StrView::npos) {
        return base::Unexpected(invalid_error("text contains a character forbidden by XML 1.0"));
    }
    return {};
}

Result<i64> signed_decimal(base::StrView value);
Result<engrave::ElementId> eid(const Json &value);
Result<engrave::Fraction> fraction(const Json &value);
Result<engrave::Address> address(const Json &value);
// A compact {measure, staff?, voice?, offset?} object; the engine resolves it when its operation runs.
bool is_relative_position(const Json &value);
Result<engrave::RelativePosition> relative_position(const Json &value);
Result<engrave::EditAddress> edit_address(const Json &value);
Result<engrave::Ref> ref(const Json &value, bool allow_op, usize before);
Result<engrave::ScoreSel> score(const Json &value);
base::StrView grace_kind_name(engrave::GraceKind kind);
base::Optional<engrave::GraceKind> grace_kind(base::StrView name);
Result<engrave::Value> value(const Json &j, engrave::ValueKind kind, base::StrView path);
base::String path_text(base::StrView value);

inline constexpr auto non_null_field = base::json_check(
    [](const auto &v) -> base::StrView { return v.is_null() ? base::StrView("wrong type; expected a non-null value") : base::StrView{}; });

inline constexpr auto filename_check = base::json_check([](const base::String &s) -> base::StrView {
    if (utf8_exceeds_length(s.view(), 4096)) return "text too long; expected at most 4096 Unicode characters";
    if (s.empty() || s.contains('\0')) return "invalid path; expected a nonempty path without NUL";
    return {};
});

inline constexpr auto xml_text_check = base::json_check([](const base::String &s) -> base::StrView {
    return validate_xml_text(s.view()) ? base::StrView{} : base::StrView("invalid XML character; expected XML 1.0 text");
});

template <usize Max>
struct WireText {
    base::String value{};
};

template <i32 Min, i32 Max>
struct WireInt {
    i32 value = 0;
};

struct WireFilename {
    base::String value{};
};

struct WireRevision {
    u64 value = 0;
};

using SoundFontSelector = std::variant<i32, base::String>;

inline constexpr auto soundfont_check = base::json_check([](const SoundFontSelector &sf) -> base::StrView {
    if (const auto *idx = std::get_if<i32>(&sf)) {
        if (*idx < 0) return "out of range; expected 0..2147483647";
        return {};
    }
    const auto &s = std::get<base::String>(sf);
    if (utf8_exceeds_length(s.view(), 4096)) return "text too long; expected at most 4096 Unicode characters";
    if (s.contains('\0')) return "invalid SoundFont selector; expected a string without NUL";
    return {};
});

inline constexpr auto bit_depth_check = base::json_check([](i32 v) -> base::StrView {
    return (v == 0 || v == 16 || v == 24 || v == 32) ? base::StrView{} : base::StrView("invalid bit depth; expected 0, 16, 24 or 32");
});

struct AudioTrackWire {
    i32 track = 0;
    base::JsonNullable<f64> volume_db{};
    base::JsonNullable<f64> balance{};
    base::JsonNullable<bool> mute{};
    base::JsonNullable<bool> solo{};
    base::JsonNullable<SoundFontSelector> soundfont{};
    base::JsonNullable<base::String> preset{};
};

struct ExportOptionsWire {
    base::JsonNullable<bool> midi_expand_repeats{};
    base::JsonNullable<bool> midi_rpns{};
    base::JsonNullable<base::String> native_version{};
    base::JsonNullable<i32> first_page{};
    base::JsonNullable<i32> last_page{};
    base::JsonNullable<i32> dpi{};
    base::JsonNullable<bool> background{};
    base::JsonNullable<bool> transparent{};
    base::JsonNullable<i32> bitrate_kbps{};
    base::JsonNullable<i32> bit_depth{};
    base::JsonNullable<bool> use_repeats{};
    base::JsonNullable<f64> master_volume_db{};
    base::JsonNullable<f64> master_balance{};
    base::JsonNullable<base::Vec<AudioTrackWire>> tracks{};
    base::JsonNullable<bool> reverb{};
    base::JsonNullable<f64> reverb_send{};
    base::JsonNullable<i32> sample_rate{};
};

enum class ExportFormatWire : u8 {
    MSCZ,
    MSCX,
    MUSIC_XML,
    MXL,
    MIDI,
    PDF,
    PNG,
    SVG,
    WAV,
    FLAC,
    OPUS,
    MP3,
    MEASURE_POSITIONS,
    SEGMENT_POSITIONS,
};

struct ScoreExportWire {
    base::String document{};
    base::JsonNullable<WireRevision> expected_revision{};
    ExportFormatWire format = ExportFormatWire::MSCZ;
    base::String path{};
    base::JsonNullable<engrave::ElementId> excerpt{};
    base::JsonNullable<ExportOptionsWire> options{};
};

struct QueryFilterWire {
    base::JsonNullable<engrave::ElementId> excerpt{};
    base::Vec<WireText<4096>> types{};
    base::JsonNullable<i32> first_measure{};
    base::JsonNullable<i32> measure_count{};
    base::JsonNullable<engrave::ElementId> from_measure{};
    base::JsonNullable<engrave::ElementId> to_measure{};
    base::Vec<WireInt<1, k_max_i32>> staves{};
    base::Vec<WireInt<1, 4>> voices{};
    base::JsonNullable<engrave::Fraction> from_tick{};
    base::JsonNullable<engrave::Fraction> to_tick{};
    base::Vec<WireText<4096>> props{};
    bool layout_boxes = false;
    base::JsonNullable<usize> limit{};
    base::JsonNullable<usize> cursor{};
};

struct SegmentAddressWire {
    engrave::ElementId measure{};
    i32 staff = 0;
    i32 voice = 0;
    engrave::Fraction tick{};
    base::String segment_kind{};
};

struct PageAddressWire {
    base::JsonNullable<engrave::ElementId> excerpt{};
    i32 index = 0;
};

struct SystemAddressWire {
    base::JsonNullable<engrave::ElementId> excerpt{};
    i32 page = 0;
    i32 index = 0;
};

struct SpannerSegmentAddressWire {
    engrave::ElementId spanner{};
    i32 index = 0;
};

using AddressWire = std::variant<SegmentAddressWire, PageAddressWire, SystemAddressWire, SpannerSegmentAddressWire>;
using QueryTargetWire = std::variant<engrave::ElementId, AddressWire>;

engrave::Query query_from_wire(QueryFilterWire &&wire);
engrave::Address address_from_wire(AddressWire &&wire);
engrave::Ref query_target_from_wire(QueryTargetWire &&wire);

struct RelativePositionWire {
    i32 measure = 0;
    base::JsonNullable<engrave::Fraction> offset{};
    base::JsonNullable<i32> staff{};
    base::JsonNullable<i32> voice{};
};

struct OpRefWire {
    i32 from_op = 0;
    i32 item = 0;
};

struct MidiNoteWire {
    i32 pitch = 0;
    base::JsonNullable<i32> tpc{};
};

struct NamedPropWire {
    base::String name{};
    Json value{};
};

} // namespace music::api::detail

namespace base {

template <>
struct JsonCodec<engrave::ElementId> {
    static constexpr auto json_kind_mask = JsonKindMask::String;

    static bool read_dom(JsonRef ref, engrave::ElementId &out, JsonDecodeError &err) {
        const auto s = ref.try_str();
        if (!s) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail.assign("invalid element ID; expected a canonical EID");
            return false;
        }
        auto id = engrave::element_id_from_string(*s);
        if (!id || engrave::to_string(*id) != *s) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail.assign("invalid element ID; expected a canonical EID");
            return false;
        }
        out = *id;
        return true;
    }

    static void write(JsonWriter &w, const engrave::ElementId &id) { w.write_string(engrave::to_string(id).view()); }

    static Json write_dom(const engrave::ElementId &id) { return Json(engrave::to_string(id)); }
};

template <>
struct JsonCodec<engrave::Fraction> {
    static constexpr auto json_kind_mask = JsonKindMask::String;

    static bool read_dom(JsonRef ref, engrave::Fraction &out, JsonDecodeError &err) {
        const auto s = ref.try_str();
        if (!s) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail.assign("invalid fraction; expected 0 or numerator/positive-denominator");
            return false;
        }
        if (*s == "0") {
            out = engrave::Fraction{0, 1};
            return true;
        }
        const auto slash = s->find('/');
        if (slash == StrView::npos) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail.assign("invalid fraction; expected 0 or numerator/positive-denominator");
            return false;
        }
        auto n = music::api::detail::signed_decimal(s->substr(0, slash));
        if (!n) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail.assign("invalid fraction; expected 0 or numerator/positive-denominator");
            return false;
        }
        auto d = music::api::detail::signed_decimal(s->substr(slash + 1));
        if (!d || *d <= 0) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail.assign("invalid fraction; expected 0 or numerator/positive-denominator");
            return false;
        }
        out = engrave::Fraction{*n, *d};
        return true;
    }

    static void write(JsonWriter &w, engrave::Fraction f) {
        if (!f.num) {
            w.write_string("0");
            return;
        }
        const auto d = base::gcd(f.num, f.den);
        w.write_string(base::format("{}/{}", f.num / d, f.den / d).view());
    }

    static Json write_dom(engrave::Fraction f) {
        if (!f.num) return Json("0");
        const auto d = base::gcd(f.num, f.den);
        return Json(base::format("{}/{}", f.num / d, f.den / d));
    }
};

template <usize Max>
struct JsonCodec<music::api::detail::WireText<Max>> {
    static constexpr auto json_kind_mask = JsonKindMask::String;

    static bool read_dom(JsonRef ref, music::api::detail::WireText<Max> &out, JsonDecodeError &err) {
        const auto s = ref.try_str();
        if (!s) {
            err.code = JsonErrorCode::ExpectedString;
            err.detail.assign("expected string");
            return false;
        }
        if (music::utf8_exceeds_length(*s, Max)) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail = base::format("text too long; expected at most {} Unicode characters", Max);
            return false;
        }
        out.value.assign(*s);
        return true;
    }
};

template <i32 Min, i32 Max>
struct JsonCodec<music::api::detail::WireInt<Min, Max>> {
    static constexpr auto json_kind_mask = JsonKindMask::Number;

    static bool read_dom(JsonRef ref, music::api::detail::WireInt<Min, Max> &out, JsonDecodeError &err) {
        const auto v = ref.try_int<i32>();
        if (!v || *v < Min || *v > Max) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail = base::format("invalid integer; expected {}..{}", Min, Max);
            return false;
        }
        out.value = *v;
        return true;
    }
};

template <>
struct JsonCodec<music::api::detail::WireFilename> {
    static constexpr auto json_kind_mask = JsonKindMask::String;

    static bool read_dom(JsonRef ref, music::api::detail::WireFilename &out, JsonDecodeError &err) {
        const auto s = ref.try_str();
        if (!s) {
            err.code = JsonErrorCode::ExpectedString;
            err.detail.assign("expected string");
            return false;
        }
        if (music::utf8_exceeds_length(*s, 4096)) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail.assign("text too long; expected at most 4096 Unicode characters");
            return false;
        }
        if (s->empty() || s->contains('\0')) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail.assign("invalid path; expected a nonempty path without NUL");
            return false;
        }
        out.value.assign(*s);
        return true;
    }
};

template <>
struct JsonCodec<music::api::detail::WireRevision> {
    static constexpr auto json_kind_mask = JsonKindMask::String;

    static bool read_dom(JsonRef ref, music::api::detail::WireRevision &out, JsonDecodeError &err) {
        if (!ref.is_string()) {
            err.code = JsonErrorCode::ExpectedString;
            err.detail.assign("expected string");
            return false;
        }
        auto rev = music::api::decode_revision(*ref.ptr());
        if (!rev) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail.assign("invalid revision; expected a canonical unsigned decimal string");
            return false;
        }
        out.value = *rev;
        return true;
    }
};

template <>
struct JsonEnum<engrave::Format> {
    static constexpr Array<Pair<StrView, engrave::Format>, 7> table{{
        {"mscz", engrave::Format::MSCZ},
        {"mscx", engrave::Format::MSCX},
        {"musicxml", engrave::Format::MUSIC_XML},
        {"mxl", engrave::Format::MXL},
        {"midi", engrave::Format::MIDI},
        {"guitarpro", engrave::Format::GUITAR_PRO},
        {"mnx", engrave::Format::MNX},
    }};
};

template <>
struct JsonCodec<engrave::Format> : music::api::detail::WireEnumCodec<engrave::Format> {};

template <>
struct JsonEnum<engrave::RenderFormat> {
    static constexpr Array<Pair<StrView, engrave::RenderFormat>, 3> table{{
        {"pdf", engrave::RenderFormat::PDF},
        {"png", engrave::RenderFormat::PNG},
        {"svg", engrave::RenderFormat::SVG},
    }};
};

template <>
struct JsonEnum<engrave::AudioFormat> {
    static constexpr Array<Pair<StrView, engrave::AudioFormat>, 4> table{{
        {"wav", engrave::AudioFormat::WAV},
        {"flac", engrave::AudioFormat::FLAC},
        {"opus", engrave::AudioFormat::OPUS},
        {"mp3", engrave::AudioFormat::MP3},
    }};
};

template <>
struct JsonEnum<engrave::ValueKind> {
    using K = engrave::ValueKind;
    static constexpr Array<Pair<StrView, K>, 11> table{{
        {"bool", K::BOOL},
        {"int", K::INT},
        {"real", K::REAL},
        {"string", K::STRING},
        {"point", K::POINT},
        {"size", K::SIZE},
        {"color", K::COLOR},
        {"fraction", K::FRACTION},
        {"enum", K::ENUM},
        {"int_list", K::INT_LIST},
        {"opaque", K::OPAQUE},
    }};
};

template <>
struct JsonEnum<engrave::Unit> {
    using U = engrave::Unit;
    static constexpr Array<Pair<StrView, U>, 5> table{{
        {"none", U::NONE},
        {"spatium", U::SPATIUM},
        {"absolute", U::ABSOLUTE},
        {"millimetre", U::MILLIMETRE},
        {"degree", U::DEGREE},
    }};
};

template <>
struct JsonEnum<engrave::Severity> {
    using S = engrave::Severity;
    static constexpr Array<Pair<StrView, S>, 2> table{{
        {"info", S::INFO},
        {"warning", S::WARNING},
    }};
};

template <>
struct JsonMeta<engrave::Point> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::Size> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::Color> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::Opaque> {
    static constexpr Pair<StrView, StrView> const_tag{"kind", "opaque"};
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonCodec<engrave::Value> {
    static Json write_dom(const engrave::Value &v) { return music::api::encode(v); }
};

template <>
struct JsonMeta<engrave::PropertyRead> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::Diagnostic> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::ScoreSel> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::LayoutBox> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::AudioMix> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::AudioTrackInfo> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::AudioTracks> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::PropInfo> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::TypeInfo> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::StyleInfo> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::ExportWarningObject> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::ExportWarning> {
    static constexpr auto order = JsonFieldOrder::Sorted;
    static constexpr auto fields = json_fields(json_field(&engrave::ExportWarning::code, json_key("code")),
                                               json_field(&engrave::ExportWarning::message, json_key("message")),
                                               json_field(&engrave::ExportWarning::object, json_key("object")));
};

template <>
struct JsonMeta<engrave::PositionElement> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::PositionEvent> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonEnum<music::api::detail::ExportFormatWire> {
    using F = music::api::detail::ExportFormatWire;
    static constexpr Array<Pair<StrView, F>, 14> table{{
        {"mscz", F::MSCZ},
        {"mscx", F::MSCX},
        {"musicxml", F::MUSIC_XML},
        {"mxl", F::MXL},
        {"midi", F::MIDI},
        {"pdf", F::PDF},
        {"png", F::PNG},
        {"svg", F::SVG},
        {"wav", F::WAV},
        {"flac", F::FLAC},
        {"opus", F::OPUS},
        {"mp3", F::MP3},
        {"measure_positions", F::MEASURE_POSITIONS},
        {"segment_positions", F::SEGMENT_POSITIONS},
    }};
};

template <>
struct JsonCodec<music::api::detail::ExportFormatWire> : music::api::detail::WireEnumCodec<music::api::detail::ExportFormatWire> {};

template <>
struct JsonMeta<music::api::detail::SoundFontSelector> {
    static constexpr bool by_kind = true;
};

template <>
struct JsonMeta<music::api::detail::AudioTrackWire> {
    using T = music::api::detail::AudioTrackWire;
    static constexpr auto fields =
        json_fields(json_field(&T::track, json_range(0, music::api::detail::k_max_i32)),
                    json_field(&T::volume_db, music::api::detail::non_null_field, json_range(-120.0, 24.0)),
                    json_field(&T::balance, music::api::detail::non_null_field, json_range(-1.0, 1.0)),
                    json_field(&T::mute, music::api::detail::non_null_field), json_field(&T::solo, music::api::detail::non_null_field),
                    json_field(&T::soundfont, music::api::detail::soundfont_check),
                    json_field(&T::preset, music::api::detail::non_null_field, json_max_chars(4096)));
};

template <>
struct JsonMeta<music::api::detail::ExportOptionsWire> {
    using T = music::api::detail::ExportOptionsWire;
    static constexpr auto fields = json_fields(
        json_field(&T::midi_expand_repeats, music::api::detail::non_null_field),
        json_field(&T::midi_rpns, music::api::detail::non_null_field),
        json_field(&T::native_version, music::api::detail::non_null_field, json_max_chars(4096)),
        json_field(&T::first_page, music::api::detail::non_null_field, json_range(0, music::api::detail::k_max_i32)),
        json_field(&T::last_page, music::api::detail::non_null_field, json_range(-1, music::api::detail::k_max_i32)),
        json_field(&T::dpi, music::api::detail::non_null_field, json_range(36, 1200)),
        json_field(&T::background, music::api::detail::non_null_field), json_field(&T::transparent, music::api::detail::non_null_field),
        json_field(&T::bitrate_kbps, music::api::detail::non_null_field, json_range(0, 512)),
        json_field(&T::bit_depth, music::api::detail::non_null_field, json_range(0, 32), music::api::detail::bit_depth_check),
        json_field(&T::use_repeats, music::api::detail::non_null_field),
        json_field(&T::master_volume_db, music::api::detail::non_null_field, json_range(-120.0, 24.0)),
        json_field(&T::master_balance, music::api::detail::non_null_field, json_range(-1.0, 1.0)),
        json_field(&T::tracks, music::api::detail::non_null_field), json_field(&T::reverb, music::api::detail::non_null_field),
        json_field(&T::reverb_send, music::api::detail::non_null_field),
        json_field(&T::sample_rate, music::api::detail::non_null_field, json_range(1, 384000)));
};

template <>
struct JsonMeta<music::api::detail::ScoreExportWire> {
    using T = music::api::detail::ScoreExportWire;
    static constexpr auto fields =
        json_fields(json_field(&T::document, json_max_chars(128)), json_field(&T::expected_revision, music::api::detail::non_null_field),
                    json_field(&T::path, music::api::detail::filename_check), json_field(&T::excerpt, music::api::detail::non_null_field),
                    json_field(&T::options, music::api::detail::non_null_field));
};

template <>
struct JsonMeta<music::api::detail::QueryFilterWire> {
    using T = music::api::detail::QueryFilterWire;
    static constexpr auto fields = json_fields(
        json_field(&T::excerpt, music::api::detail::non_null_field), json_field(&T::types, json_default),
        json_field(&T::first_measure, music::api::detail::non_null_field, json_range(1, music::api::detail::k_max_i32)),
        json_field(&T::measure_count, music::api::detail::non_null_field, json_range(1, 128)),
        json_field(&T::from_measure, music::api::detail::non_null_field), json_field(&T::to_measure, music::api::detail::non_null_field),
        json_field(&T::staves, json_default), json_field(&T::voices, json_default),
        json_field(&T::from_tick, music::api::detail::non_null_field), json_field(&T::to_tick, music::api::detail::non_null_field),
        json_field(&T::props, json_default), json_field(&T::layout_boxes, json_default),
        json_field(&T::limit, music::api::detail::non_null_field, json_range(usize{1}, usize{4096})),
        json_field(&T::cursor, music::api::detail::non_null_field, json_range(usize{0}, usize{4096})));

    static bool validate(const T &v, JsonDecodeError &err) {
        if ((v.first_measure.has_value() || v.measure_count.has_value()) && (v.from_measure.has_value() || v.to_measure.has_value())) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("first_measure");
            err.detail.assign("mixed selectors; expected either measure numbers or EIDs");
            return false;
        }
        return true;
    }
};

template <>
struct JsonMeta<music::api::detail::SegmentAddressWire> {
    using T = music::api::detail::SegmentAddressWire;
    static constexpr Pair<StrView, StrView> const_tag{"kind", "segment"};
    static constexpr auto fields = json_fields(json_field(&T::staff, json_range(1, music::api::detail::k_max_i32)),
                                               json_field(&T::voice, json_range(1, 4)), json_field(&T::segment_kind, json_max_chars(128)));
};

template <>
struct JsonMeta<music::api::detail::PageAddressWire> {
    using T = music::api::detail::PageAddressWire;
    static constexpr Pair<StrView, StrView> const_tag{"kind", "page"};
    static constexpr auto fields = json_fields(json_field(&T::excerpt, music::api::detail::non_null_field),
                                               json_field(&T::index, json_range(0, music::api::detail::k_max_i32)));
};

template <>
struct JsonMeta<music::api::detail::SystemAddressWire> {
    using T = music::api::detail::SystemAddressWire;
    static constexpr Pair<StrView, StrView> const_tag{"kind", "system"};
    static constexpr auto fields = json_fields(json_field(&T::excerpt, music::api::detail::non_null_field),
                                               json_field(&T::page, json_range(0, music::api::detail::k_max_i32)),
                                               json_field(&T::index, json_range(0, music::api::detail::k_max_i32)));
};

template <>
struct JsonMeta<music::api::detail::SpannerSegmentAddressWire> {
    using T = music::api::detail::SpannerSegmentAddressWire;
    static constexpr Pair<StrView, StrView> const_tag{"kind", "spanner_segment"};
    static constexpr auto fields = json_fields(json_field(&T::index, json_range(0, music::api::detail::k_max_i32)));
};

template <>
struct JsonMeta<music::api::detail::AddressWire> {
    static constexpr auto tag = json_tag("kind", Array<StrView, 4>{"segment", "page", "system", "spanner_segment"});
};

template <>
struct JsonMeta<music::api::detail::QueryTargetWire> {
    static constexpr bool by_kind = true;
};

template <>
struct JsonMeta<music::api::detail::RelativePositionWire> {
    using T = music::api::detail::RelativePositionWire;
    static constexpr auto fields = json_fields(
        json_field(&T::measure, json_range(1, music::api::detail::k_max_i32)), json_field(&T::offset, music::api::detail::non_null_field),
        json_field(&T::staff, music::api::detail::non_null_field, json_range(1, music::api::detail::k_max_i32)),
        json_field(&T::voice, music::api::detail::non_null_field, json_range(1, 4)));
};

template <>
struct JsonMeta<music::api::detail::OpRefWire> {
    using T = music::api::detail::OpRefWire;
    static constexpr auto fields = json_fields(json_field(&T::from_op, json_range(0, 1023)), json_field(&T::item, json_range(0, 65535)));
};

template <>
struct JsonMeta<music::api::detail::MidiNoteWire> {
    using T = music::api::detail::MidiNoteWire;
    static constexpr auto fields =
        json_fields(json_field(&T::pitch, json_range(0, 127)), json_field(&T::tpc, music::api::detail::non_null_field, json_range(-8, 40)));
};

template <>
struct JsonMeta<music::api::detail::NamedPropWire> {
    using T = music::api::detail::NamedPropWire;
    static constexpr auto fields = json_fields(json_field(&T::name, json_max_chars(4096)));
};

} // namespace base
