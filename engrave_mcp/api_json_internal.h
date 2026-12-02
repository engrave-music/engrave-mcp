#pragma once

#include <loia/algo.h>
#include <loia/array.h>
#include <loia/charconv.h>
#include <loia/fmt.h>
#include <loia/json_reflect.h>
#include <loia/optional.h>
#include <loia/span.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/utility.h>
#include <loia/variant.h>
#include <loia/vec.h>

#include "api_json.h"
#include "json_enum.h"
#include "runtime_limits.h"
#include "types.h"
#include "utf8_text.h"

namespace music::api::detail {

inline HostError host_error(HostErrorCode code, loia::String message) { return HostError{.code = code, .message = loia::move(message)}; }

inline HostError invalid_error(loia::String message) { return host_error(HostErrorCode::INVALID_ARGUMENT, loia::move(message)); }

// Unknown field names may contain NUL; a diagnostic keeps only the text before it.
inline void truncate_at_nul(loia::String &message) noexcept {
    if (const auto nul = message.find('\0')) message.resize(*nul);
}

inline HostError field_error(loia::StrView path, loia::StrView why, loia::StrView expected) {
    auto message = loia::format("{}: {}; expected {}", path.empty() ? loia::StrView("arguments") : path, why, expected);
    truncate_at_nul(message);
    return invalid_error(loia::move(message));
}

inline loia::StrView decode_error_detail(const loia::JsonDecodeError &err) noexcept {
    using loia::JsonErrorCode;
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
        case JsonErrorCode::ConstraintViolated: return err.detail.empty() ? loia::StrView("invalid value") : err.detail.view();
        default: return err.detail.empty() ? loia::json_error_code_name(err.code) : err.detail.view();
    }
}

inline HostError decode_error(const loia::JsonDecodeError &err, loia::StrView prefix = {}) {
    loia::String full_path;
    if (prefix.empty() && err.path.empty()) {
        full_path.assign("arguments");
    } else if (prefix.empty()) {
        full_path = err.path;
    } else if (err.path.empty()) {
        full_path.assign(prefix);
    } else if (err.path.starts_with("[")) {
        full_path = loia::format("{}{}", prefix, err.path);
    } else {
        full_path = loia::format("{}.{}", prefix, err.path);
    }
    auto message = loia::format("{}: {}", full_path, decode_error_detail(err));
    truncate_at_nul(message);
    return invalid_error(loia::move(message));
}

// Decodes through the type's reflection or JsonCodec; failures name `path` and the offending field.
template <class T>
Result<T> decode_as(loia::JsonRef j, loia::StrView path = {}) {
    auto parsed = loia::from_json_dom<T>(j);
    if (!parsed) return loia::Unexpected(decode_error(parsed.error(), path));
    return loia::move(*parsed);
}

// Canonical means formatting the value reproduces the text, so "01", "+1" and "-0" are rejected.
template <class T>
[[nodiscard]] loia::Optional<T> canonical_decimal(loia::StrView text) {
    const auto value = loia::from_chars<T>(text);
    if (!value || loia::format("{}", *value) != text) return loia::nullopt;
    return *value;
}

// "0", or a canonical numerator over a canonical positive denominator.
[[nodiscard]] inline loia::Optional<engrave::Fraction> parse_fraction(loia::StrView text) {
    if (text == "0") return engrave::Fraction{0, 1};
    const auto slash = text.find('/');
    if (!slash) return loia::nullopt;
    const auto num = canonical_decimal<i64>(text.substr(0, *slash));
    const auto den = canonical_decimal<i64>(text.substr(*slash + 1));
    if (!num || !den || *den <= 0) return loia::nullopt;
    return engrave::Fraction{*num, *den};
}

[[nodiscard]] inline loia::Optional<engrave::ElementId> parse_eid(loia::StrView text) {
    auto id = engrave::element_id_from_string(text);
    if (!id || engrave::to_string(*id) != text) return loia::nullopt;
    return *id;
}

// Unreduced keeps written terms such as a 6/8 time signature; reduced zero is "0".
[[nodiscard]] inline loia::String format_fraction(engrave::Fraction f, bool reduce = true) {
    if (reduce) {
        if (!f.num) return "0";
        const auto divisor = loia::gcd(f.num, f.den);
        f.num /= divisor;
        f.den /= divisor;
    }
    return loia::format("{}/{}", f.num, f.den);
}

template <class E>
struct WireEnumCodec {
    static constexpr auto json_kind_mask = loia::JsonKindMask::String;

    static bool read(loia::JsonReader &r, E &out, loia::JsonDecodeError &err) {
        loia::StrView s{};
        loia::String scratch;
        if (!r.read_string_view(s, scratch)) {
            const auto &re = r.error();
            err.code = re ? re.code : loia::JsonErrorCode::ExpectedString;
            err.offset = re ? re.offset : r.offset();
            err.detail.assign(re ? re.detail : loia::StrView("expected string"));
            return false;
        }
        if (const auto value = json_enum_find<E>(s)) {
            out = *value;
            return true;
        }
        err.code = loia::JsonErrorCode::ConstraintViolated;
        err.offset = r.offset();
        err.detail.assign("invalid choice; expected a listed token");
        return false;
    }

    static bool read_dom(loia::JsonRef ref, E &out, loia::JsonDecodeError &err) {
        const auto s = ref.try_str();
        if (!s) {
            err.code = loia::JsonErrorCode::ExpectedString;
            err.detail.assign("expected string");
            return false;
        }
        if (const auto value = json_enum_find<E>(*s)) {
            out = *value;
            return true;
        }
        err.code = loia::JsonErrorCode::ConstraintViolated;
        err.detail.assign("invalid choice; expected a listed token");
        return false;
    }

    static void write(loia::JsonWriter &w, E val) {
        if (const auto name = json_enum_name(val); !name.empty()) {
            w.write_string(name);
        } else {
            w.write_null();
        }
    }

    static Json write_dom(E val) {
        const auto name = json_enum_name(val);
        return name.empty() ? Json(nullptr) : Json(name);
    }
};

// Engine indices are 0-based with -1 for "none"; the wire is 1-based with null for "none". Widened so max_i32 + 1 cannot overflow.
inline Json one_based(i64 index) { return index >= 0 ? Json(index + 1) : Json(nullptr); }

inline loia::Optional<i64> one_based_opt(i64 index) noexcept { return index >= 0 ? loia::Optional<i64>(index + 1) : loia::nullopt; }

// Text persisted to MSCX/MusicXML must satisfy XML 1.0 character rules.
inline Result<void> validate_xml_text(loia::StrView value) {
    for (unsigned char c : value) {
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') {
            return loia::Unexpected(invalid_error("text contains a character forbidden by XML 1.0"));
        }
    }
    if (value.contains("\xef\xbf\xbe") || value.contains("\xef\xbf\xbf")) {
        return loia::Unexpected(invalid_error("text contains a character forbidden by XML 1.0"));
    }
    return {};
}

Result<engrave::Value> value(loia::JsonRef j, engrave::ValueKind kind, loia::StrView path);
loia::String path_text(loia::StrView value);

inline constexpr auto filename_check = loia::json_check([](const loia::String &s) -> loia::StrView {
    if (utf8_exceeds_length(s.view(), text_max_chars)) return "text too long; expected at most 4096 Unicode characters";
    if (s.empty() || s.contains('\0')) return "invalid path; expected a nonempty path without NUL";
    return {};
});

inline constexpr auto xml_text_check = loia::json_check([](const loia::String &s) -> loia::StrView {
    return validate_xml_text(s.view()) ? loia::StrView{} : loia::StrView("invalid XML character; expected XML 1.0 text");
});

template <usize Max>
struct WireText {
    loia::String value{};
};

template <i32 Min, i32 Max>
struct WireInt {
    i32 value = 0;
};

struct WireFilename {
    loia::String value{};
};

struct WireRevision {
    u64 value = 0;
};

using SoundFontSelector = loia::Variant<i32, loia::String>;

inline constexpr auto soundfont_check = loia::json_check([](const SoundFontSelector &sf) -> loia::StrView {
    if (const auto *idx = loia::get_if<i32>(&sf)) {
        if (*idx < 0) return "out of range; expected 0..2147483647";
        return {};
    }
    const auto &s = loia::get<loia::String>(sf);
    if (utf8_exceeds_length(s.view(), text_max_chars)) return "text too long; expected at most 4096 Unicode characters";
    if (s.contains('\0')) return "invalid SoundFont selector; expected a string without NUL";
    return {};
});

inline constexpr auto bit_depth_check = loia::json_check([](i32 v) -> loia::StrView {
    return (v == 0 || v == 16 || v == 24 || v == 32) ? loia::StrView{} : loia::StrView("invalid bit depth; expected 0, 16, 24 or 32");
});

struct AudioTrackWire {
    i32 track = 0;
    loia::Optional<f64> volume_db{};
    loia::Optional<f64> balance{};
    loia::Optional<bool> mute{};
    loia::Optional<bool> solo{};
    loia::JsonNullable<SoundFontSelector> soundfont{};
    loia::Optional<loia::String> preset{};
};

struct ExportOptionsWire {
    loia::Optional<bool> midi_expand_repeats{};
    loia::Optional<bool> midi_rpns{};
    loia::Optional<loia::String> native_version{};
    loia::Optional<i32> first_page{};
    loia::Optional<i32> last_page{};
    loia::Optional<i32> dpi{};
    loia::Optional<bool> background{};
    loia::Optional<bool> transparent{};
    loia::Optional<i32> bitrate_kbps{};
    loia::Optional<i32> bit_depth{};
    loia::Optional<bool> use_repeats{};
    loia::Optional<f64> master_volume_db{};
    loia::Optional<f64> master_balance{};
    loia::Optional<loia::Vec<AudioTrackWire>> tracks{};
    loia::Optional<bool> reverb{};
    loia::Optional<f64> reverb_send{};
    loia::Optional<i32> sample_rate{};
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
    loia::String document{};
    loia::Optional<WireRevision> expected_revision{};
    ExportFormatWire format = ExportFormatWire::MSCZ;
    loia::String path{};
    loia::Optional<engrave::ElementId> excerpt{};
    loia::Optional<ExportOptionsWire> options{};
};

struct QueryFilterWire {
    loia::Optional<engrave::ElementId> excerpt{};
    loia::Vec<WireText<text_max_chars>> types{};
    loia::Optional<i32> first_measure{};
    loia::Optional<i32> measure_count{};
    loia::Optional<engrave::ElementId> from_measure{};
    loia::Optional<engrave::ElementId> to_measure{};
    loia::Vec<WireInt<1, max_i32>> staves{};
    loia::Vec<WireInt<1, max_voices>> voices{};
    loia::Optional<engrave::Fraction> from_tick{};
    loia::Optional<engrave::Fraction> to_tick{};
    loia::Vec<WireText<text_max_chars>> props{};
    bool layout_boxes = false;
    loia::Optional<usize> limit{};
    loia::Optional<usize> cursor{};
};

struct SegmentAddressWire {
    engrave::ElementId measure{};
    i32 staff = 0;
    i32 voice = 0;
    engrave::Fraction tick{};
    loia::String segment_kind{};
};

struct PageAddressWire {
    loia::Optional<engrave::ElementId> excerpt{};
    i32 index = 0;
};

struct SystemAddressWire {
    loia::Optional<engrave::ElementId> excerpt{};
    i32 page = 0;
    i32 index = 0;
};

struct SpannerSegmentAddressWire {
    engrave::ElementId spanner{};
    i32 index = 0;
};

using AddressWire = loia::Variant<SegmentAddressWire, PageAddressWire, SystemAddressWire, SpannerSegmentAddressWire>;
using QueryTargetWire = loia::Variant<engrave::ElementId, AddressWire>;

struct RelativePositionWire {
    i32 measure = 0;
    loia::Optional<engrave::Fraction> offset{};
    loia::Optional<i32> staff{};
    loia::Optional<i32> voice{};
};

engrave::Query query_from_wire(QueryFilterWire &&wire);
engrave::SegmentAddress segment_from_wire(SegmentAddressWire &&wire);
engrave::Address address_from_wire(AddressWire &&wire);
engrave::Ref query_target_from_wire(QueryTargetWire &&wire);
engrave::RelativePosition relative_from_wire(const RelativePositionWire &wire);

struct OpRefWire {
    i32 from_op = 0;
    i32 item = 0;
};

struct MidiNoteWire {
    i32 pitch = 0;
    loia::Optional<i32> tpc{};
};

struct NamedPropWire {
    loia::String name{};
    Json value{};
};

} // namespace music::api::detail

namespace loia {

template <>
struct JsonCodec<engrave::ElementId> {
    static constexpr auto json_kind_mask = JsonKindMask::String;

    static bool read_dom(JsonRef ref, engrave::ElementId &out, JsonDecodeError &err) {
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

    static void write(JsonWriter &w, const engrave::ElementId &id) { w.write_string(engrave::to_string(id).view()); }

    static Json write_dom(const engrave::ElementId &id) { return Json(engrave::to_string(id)); }
};

template <>
struct JsonCodec<engrave::Fraction> {
    static constexpr auto json_kind_mask = JsonKindMask::String;

    static bool read_dom(JsonRef ref, engrave::Fraction &out, JsonDecodeError &err) {
        const auto s = ref.try_str();
        const auto parsed = s ? music::api::detail::parse_fraction(*s) : nullopt;
        if (!parsed) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail.assign("invalid fraction; expected 0 or numerator/positive-denominator");
            return false;
        }
        out = *parsed;
        return true;
    }

    static void write(JsonWriter &w, engrave::Fraction f) { w.write_string(music::api::detail::format_fraction(f).view()); }

    static Json write_dom(engrave::Fraction f) { return Json(music::api::detail::format_fraction(f)); }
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
            err.detail = loia::format("text too long; expected at most {} Unicode characters", Max);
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
            err.detail = loia::format("invalid integer; expected {}..{}", Min, Max);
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
        if (music::utf8_exceeds_length(*s, music::api::text_max_chars)) {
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
        const auto s = ref.try_str();
        if (!s) {
            err.code = JsonErrorCode::ExpectedString;
            err.detail.assign("expected string");
            return false;
        }
        const auto rev = music::api::detail::canonical_decimal<u64>(*s);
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

// Listed in the order runtime_info and the score_edit kind description document them.
template <>
struct JsonEnum<engrave::GraceKind> {
    using G = engrave::GraceKind;
    static constexpr Array<Pair<StrView, G>, 8> table{{
        {"acciac", G::Acciaccatura},
        {"appog", G::Appoggiatura},
        {"grace4", G::Grace4},
        {"grace16", G::Grace16},
        {"grace32", G::Grace32},
        {"after8", G::Grace8After},
        {"after16", G::Grace16After},
        {"after32", G::Grace32After},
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
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields =
        json_fields(json_field(&T::track, json_range(0, music::max_i32)), json_field(&T::volume_db, json_range(-120.0, 24.0)),
                    json_field(&T::balance, json_range(-1.0, 1.0)), json_field(&T::soundfont, music::api::detail::soundfont_check),
                    json_field(&T::preset, json_max_chars(music::api::text_max_chars)));
};

template <>
struct JsonMeta<music::api::detail::ExportOptionsWire> {
    using T = music::api::detail::ExportOptionsWire;
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields =
        json_fields(json_field(&T::native_version, json_max_chars(music::api::text_max_chars)),
                    json_field(&T::first_page, json_range(0, music::max_i32)), json_field(&T::last_page, json_range(-1, music::max_i32)),
                    json_field(&T::dpi, json_range(36, 1200)), json_field(&T::bitrate_kbps, json_range(0, 512)),
                    json_field(&T::bit_depth, json_range(0, 32), music::api::detail::bit_depth_check),
                    json_field(&T::master_volume_db, json_range(-120.0, 24.0)), json_field(&T::master_balance, json_range(-1.0, 1.0)),
                    json_field(&T::sample_rate, json_range(1, 384000)));
};

template <>
struct JsonMeta<music::api::detail::ScoreExportWire> {
    using T = music::api::detail::ScoreExportWire;
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)),
                                               json_field(&T::path, music::api::detail::filename_check));
};

template <>
struct JsonMeta<music::api::detail::QueryFilterWire> {
    using T = music::api::detail::QueryFilterWire;
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields =
        json_fields(json_field(&T::types, json_default), json_field(&T::first_measure, json_range(1, music::max_i32)),
                    json_field(&T::measure_count, json_range(1, music::api::window_max_measures)), json_field(&T::staves, json_default),
                    json_field(&T::voices, json_default), json_field(&T::props, json_default), json_field(&T::layout_boxes, json_default),
                    json_field(&T::limit, json_range(usize{1}, music::api::query_max_results)),
                    json_field(&T::cursor, json_range(usize{0}, music::api::query_max_results)));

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
    static constexpr auto fields =
        json_fields(json_field(&T::staff, json_range(1, music::max_i32)), json_field(&T::voice, json_range(1, music::api::max_voices)),
                    json_field(&T::segment_kind, json_max_chars(music::api::segment_kind_max_chars)));
};

template <>
struct JsonMeta<music::api::detail::PageAddressWire> {
    using T = music::api::detail::PageAddressWire;
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr Pair<StrView, StrView> const_tag{"kind", "page"};
    static constexpr auto fields = json_fields(json_field(&T::index, json_range(0, music::max_i32)));
};

template <>
struct JsonMeta<music::api::detail::SystemAddressWire> {
    using T = music::api::detail::SystemAddressWire;
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr Pair<StrView, StrView> const_tag{"kind", "system"};
    static constexpr auto fields =
        json_fields(json_field(&T::page, json_range(0, music::max_i32)), json_field(&T::index, json_range(0, music::max_i32)));
};

template <>
struct JsonMeta<music::api::detail::SpannerSegmentAddressWire> {
    using T = music::api::detail::SpannerSegmentAddressWire;
    static constexpr Pair<StrView, StrView> const_tag{"kind", "spanner_segment"};
    static constexpr auto fields = json_fields(json_field(&T::index, json_range(0, music::max_i32)));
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
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields =
        json_fields(json_field(&T::measure, json_range(1, music::max_i32)), json_field(&T::staff, json_range(1, music::max_i32)),
                    json_field(&T::voice, json_range(1, music::api::max_voices)));
};

template <>
struct JsonMeta<music::api::detail::OpRefWire> {
    using T = music::api::detail::OpRefWire;
    static constexpr auto fields = json_fields(json_field(&T::from_op, json_range(0, static_cast<i32>(music::api::batch_max_ops) - 1)),
                                               json_field(&T::item, json_range(0, 65535)));
};

template <>
struct JsonMeta<music::api::detail::MidiNoteWire> {
    using T = music::api::detail::MidiNoteWire;
    static constexpr auto null_policy = JsonNullPolicy::Reject;
    static constexpr auto fields = json_fields(json_field(&T::pitch, json_range(0, 127)), json_field(&T::tpc, json_range(-8, 40)));
};

template <>
struct JsonMeta<music::api::detail::NamedPropWire> {
    using T = music::api::detail::NamedPropWire;
    static constexpr auto fields = json_fields(json_field(&T::name, json_max_chars(music::api::text_max_chars)));
};

} // namespace loia

namespace music::api::detail {

inline Result<engrave::ElementId> eid(loia::JsonRef j, loia::StrView path = {}) { return decode_as<engrave::ElementId>(j, path); }

inline Result<engrave::Fraction> fraction(loia::JsonRef j, loia::StrView path = {}) { return decode_as<engrave::Fraction>(j, path); }

} // namespace music::api::detail
