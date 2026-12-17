export module engrave_mcp.json:wire;

import :core;
import engrave;
import engrave_mcp.types;
import loia.containers.hash;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.json_meta;
import loia.text;

export namespace music::api {

// What a batch created, removed and replaced, when the caller did not ask for the IDs.
struct EditCounts {
    usize created = 0;
    usize removed = 0;
    usize replaced = 0;
};

struct HostError {
    HostErrorCode code = HostErrorCode::INVALID_ARGUMENT;
    loia::String message;
    loia::Optional<usize> op_index;
    loia::Optional<loia::String> document;
    loia::Optional<u64> current_revision;
    loia::Vec<loia::String> published_artifacts;
    loia::Vec<engrave::ExportWarning> export_warnings;
    loia::Optional<bool> poisoned;
    loia::Optional<usize> applied;
    loia::Optional<u64> revision;
    loia::Optional<loia::Vec<engrave::ElementId>> created;
    loia::Optional<loia::Vec<engrave::ElementId>> removed;
    loia::Optional<loia::Vec<engrave::ElementId>> replaced;
    loia::Optional<EditCounts> counts;
    loia::Vec<engrave::Diagnostic> diagnostics;
    engrave::Reason reason = engrave::Reason::NONE;
    loia::Optional<loia::String> field;
    loia::Optional<engrave::Position> at;
    loia::Optional<engrave::IndexRange> range;
    loia::Vec<engrave::LockConflict> lock_conflicts;
};

template <class T>
using Result = loia::Expected<T, HostError>;

struct ValueCatalogue {
    HashMap<loia::String, engrave::ValueKind> properties, styles;
};

namespace detail {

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

// Canonical means formatting the value reproduces the text, so "01", "+1" and "-0" are rejected.
template <class T>
[[nodiscard]] loia::Optional<T> canonical_decimal(loia::StrView text) {
    const auto value = loia::from_chars<T>(text);
    if (!value || loia::format("{}", *value) != text) return loia::nullopt;
    return *value;
}

// The engine's fraction tokens: "0" or canonical terms such as "3/8"; formatting reduces unless told to keep written terms.
using engrave::format_fraction;
using engrave::parse_fraction;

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

struct WireBitDepth {
    i32 value = 0; // 0 = 32-bit float ("float32"), 16/24/32 = PCM integer
};

} // namespace detail

// A part as a 1-based number or an EID.
using PartSelectorWire = loia::Variant<i32, engrave::ElementId>;
// An asset ID, or an asset name, path or "default".
using AssetSelectorWire = loia::Variant<u64, loia::String>;

// Gain and pan in the names score_export has always used.
struct MixWire {
    loia::Optional<f64> volume_db{};
    loia::Optional<f64> balance{};
    loia::Optional<bool> mute{};
    loia::Optional<bool> solo{};
};

// A playback track: a part's primary instrument unless instrument_id or chord_symbols picks another.
struct TrackWire {
    PartSelectorWire part{};
    loia::Optional<loia::String> instrument_id{};
    loia::Optional<bool> chord_symbols{};
    loia::Optional<f64> volume_db{};
    loia::Optional<f64> balance{};
    loia::Optional<bool> mute{};
    loia::Optional<bool> solo{};
    loia::Optional<AssetSelectorWire> soundfont{}; // score_export only
};

// Batch operands stay unresolved until the engine executes the operation.
struct MixTrackWire {
    Json part{};
    loia::Optional<loia::String> instrument_id{};
    loia::Optional<bool> chord_symbols{};
    loia::Optional<f64> volume_db{};
    loia::Optional<f64> balance{};
    loia::Optional<bool> mute{};
    loia::Optional<bool> solo{};
};

struct PhraseLaneWire {
    Json measure{};
    loia::Optional<engrave::Fraction> offset{};
    loia::Optional<i32> staff{};
    loia::Optional<i32> voice{};
    loia::Optional<engrave::PitchDomain> pitch_mode{};
    loia::String content{};
};

namespace detail {

inline constexpr auto part_check = loia::json_check([](const PartSelectorWire &part) -> loia::StrView {
    const auto *number = loia::get_if<i32>(&part);
    return number && *number < 1 ? loia::StrView("out of range; expected a part number from 1") : loia::StrView{};
});

inline constexpr auto asset_check = loia::json_check([](const AssetSelectorWire &asset) -> loia::StrView {
    const auto *name = loia::get_if<loia::String>(&asset);
    if (!name) return {};
    if (utf8_exceeds_length(name->view(), text_max_chars)) return "text too long; expected at most 4096 Unicode characters";
    if (name->empty() || name->contains('\0')) return "invalid asset; expected a nonempty name or path without NUL";
    return {};
});

struct ExportOptionsWire {
    loia::Optional<bool> midi_expand_repeats{};
    loia::Optional<bool> midi_rpns{};
    loia::Optional<loia::String> native_version{};
    loia::Optional<bool> fail_on_loss{};
    loia::Optional<i32> first_page{};
    loia::Optional<i32> last_page{};
    loia::Optional<i32> dpi{};
    loia::Optional<bool> background{};
    loia::Optional<bool> transparent{};
    loia::Optional<i32> bitrate_kbps{};
    loia::Optional<WireBitDepth> bit_depth{};
    loia::Optional<bool> use_repeats{};
    loia::Optional<f64> master_volume_db{};
    loia::Optional<f64> master_balance{};
    loia::Optional<loia::Vec<TrackWire>> tracks{};
    loia::Optional<bool> reverb{};
    loia::Optional<f64> reverb_send{};
    loia::Optional<i32> sample_rate{};
};

enum struct ExportFormatWire : u8 {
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

// Formats in one row accept the same options. Both the decoder and the
// score_export schema use these rows, including the formats with no options.
struct ExportCapabilities {
    loia::Span<const ExportFormatWire> formats;
    loia::Span<const loia::StrView> options;

    constexpr bool allows(loia::StrView key) const noexcept {
        for (const auto name : options) {
            if (name == key) return true;
        }
        return false;
    }
};

namespace export_formats {
using F = ExportFormatWire;
inline constexpr F native[] = {F::MSCZ, F::MSCX};
inline constexpr F midi[] = {F::MIDI};
inline constexpr F render[] = {F::PDF, F::SVG};
inline constexpr F png[] = {F::PNG};
inline constexpr F audio[] = {F::WAV, F::FLAC, F::OPUS, F::MP3};
inline constexpr F plain[] = {F::MUSIC_XML, F::MXL, F::MEASURE_POSITIONS, F::SEGMENT_POSITIONS};

inline constexpr loia::StrView native_options[] = {"native_version", "fail_on_loss"};
inline constexpr loia::StrView midi_options[] = {"midi_expand_repeats", "midi_rpns"};
inline constexpr loia::StrView render_options[] = {"first_page", "last_page", "background"};
inline constexpr loia::StrView png_options[] = {"first_page", "last_page", "background", "dpi", "transparent"};
inline constexpr loia::StrView audio_options[] = {"bitrate_kbps", "bit_depth", "use_repeats", "master_volume_db", "master_balance",
                                                  "tracks",       "reverb",    "reverb_send", "sample_rate"};

inline constexpr ExportCapabilities groups[] = {{native, native_options}, {midi, midi_options},   {render, render_options},
                                                {png, png_options},       {audio, audio_options}, {plain, {}}};
} // namespace export_formats

constexpr const ExportCapabilities &export_capabilities(ExportFormatWire format) noexcept {
    for (const auto &group : export_formats::groups) {
        for (const auto candidate : group.formats) {
            if (candidate == format) return group;
        }
    }
    loia::panic("missing export format capabilities");
}

struct ScoreExportWire {
    loia::String document{};
    loia::Optional<WireRevision> expected_revision{};
    ExportFormatWire format = ExportFormatWire::MSCZ;
    loia::String path{};
    loia::Optional<engrave::ElementId> excerpt{};
    loia::Optional<ExportOptionsWire> options{};
};

struct QueryFilterWire {
    loia::Optional<loia::Vec<WireText<text_max_chars>>> types{};
    loia::Optional<i32> measure{};
    loia::Optional<i32> count{};
    loia::Optional<engrave::ElementId> from_measure{};
    loia::Optional<engrave::ElementId> to_measure{};
    loia::Optional<loia::Vec<WireInt<1, max_i32>>> staves{};
    loia::Optional<loia::Vec<WireInt<1, max_voices>>> voices{};
    loia::Optional<engrave::Fraction> from_tick{};
    loia::Optional<engrave::Fraction> to_tick{};
    loia::Optional<engrave::Fraction> from_offset{};
    loia::Optional<engrave::Fraction> to_offset{};
    loia::Optional<loia::Vec<WireText<text_max_chars>>> props{};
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

// A MIDI number or a spelled pitch such as "Eb4".
using PitchWire = loia::Variant<i32, loia::String>;

// A compact selector: the live element at an onset. Its ordinals are 1-based.
struct ElementAtWire {
    inline bool has_type(loia::StrView lower) const {
        if (!type || type->size() != lower.size()) return false;
        for (loia::usize i = 0; i < lower.size(); ++i) {
            if (loia::to_ascii_lower((*type)[i]) != lower[i]) return false;
        }
        return true;
    }

    loia::Optional<i32> measure{};
    loia::Optional<i32> part{};
    loia::Optional<engrave::Fraction> offset{};
    loia::Optional<i32> staff{};
    loia::Optional<i32> voice{};
    loia::Optional<i32> note{};
    loia::Optional<PitchWire> pitch{};
    loia::Optional<loia::String> type{};
    loia::Optional<i32> index{};
};

// A score_query properties target: an EID, an address or a compact selector, already converted for the engine.
// Its codec sits beside the ElementId codec in engrave_mcp.decode_internal.
struct QueryTargetWire {
    engrave::Ref ref{};
};

// An authored sub-element of a source element, addressed without layout. Ordinals are 1-based.
struct AuthoredTargetWire {
    engrave::ElementId owner{};
    loia::String role{};
    loia::Optional<i32> ordinal{};
    loia::Optional<i32> subordinal{};
};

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

namespace args_wire {

enum struct QueryMode : u8 { ELEMENTS, PROPERTIES, AUDIO_MIX, LINT };
enum struct LayoutMode : u8 { PAGES, BOXES, LINT, DRIFT };
enum struct ReadFormat : u8 { TEXT, EVENTS, BOTH };
enum struct RuntimeScope : u8 { OVERVIEW, TEMPLATES, INSTRUMENTS, TYPES, TYPE, STYLES, OPS };
enum struct CheckpointAction : u8 { SAVE, RESTORE, DROP, LIST };

struct ScoreOpenArgs {
    loia::Optional<loia::String> path{};
    loia::Optional<loia::String> data{};
    loia::Optional<engrave::Format> format{};
    loia::Optional<loia::String> filename_hint{};
    loia::Optional<bool> strict_ids{};
};

struct ScoreCreateArgs {
    static constexpr loia::StrView default_template_id = "Treble_Clef";

    loia::Optional<loia::String> template_id{};
    loia::Optional<loia::String> template_path{};
    loia::Optional<loia::String> title{};
    loia::Optional<loia::String> subtitle{};
    loia::Optional<loia::String> composer{};
    loia::Optional<loia::String> lyricist{};
    loia::Optional<loia::Vec<WireText<text_max_chars>>> parts{};
    loia::Optional<i32> key{};
    loia::Optional<engrave::Fraction> meter{};
    loia::Optional<double> tempo{};
    loia::Optional<i32> measures{};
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

struct ScoreLayoutArgs {
    loia::String document{};
    loia::Optional<WireRevision> expected_revision{};
    LayoutMode mode{};
    loia::Optional<QueryFilterWire> query{};
    loia::Optional<engrave::ElementId> excerpt{};
    loia::Optional<loia::String> checkpoint{};
};

struct ScoreReadMusicArgs {
    loia::String document{};
    loia::Optional<WireRevision> expected_revision{};
    loia::Optional<engrave::ElementId> excerpt{};
    loia::Optional<i32> measure{};
    loia::Optional<i32> count{};
    loia::Optional<loia::Vec<WireInt<1, max_i32>>> staves{};
    loia::Optional<loia::Vec<WireInt<1, max_voices>>> voices{};
    loia::Optional<bool> include_ids{};
    loia::Optional<ReadFormat> format{};
};

// Decoded synchronously while the tool arguments own the DOM.
struct ArrayView {
    loia::Span<const Json> elements{};
};

struct ScoreEditArgs {
    loia::String document{};
    loia::Optional<WireRevision> expected_revision{};
    loia::Optional<engrave::ElementId> excerpt{};
    loia::Optional<bool> atomic{};
    loia::Optional<bool> include_ids{};
    ArrayView ops{};
};

struct RuntimeInfoArgs {
    loia::Optional<RuntimeScope> scope{};
    loia::Optional<loia::String> query{};
    loia::Optional<loia::String> type{};
    loia::Optional<loia::String> op{};
};

struct CheckpointArgs {
    loia::String document{};
    CheckpointAction action = CheckpointAction::SAVE;
    loia::Optional<loia::String> name{};
    loia::Optional<WireRevision> expected_revision{};
};

struct RuntimeConfigureArgs {
    loia::Optional<WireFilename> add_font{};
    loia::Optional<loia::Vec<AssetSelectorWire>> soundfonts{};
};

} // namespace args_wire
} // namespace detail
} // namespace music::api

export namespace loia {

template <>
struct JsonCodec<music::api::detail::args_wire::ArrayView> {
    static constexpr auto json_kind_mask = JsonKindMask::Array;

    static bool read_dom(JsonRef ref, music::api::detail::args_wire::ArrayView &out, JsonDecodeError &err) {
        if (!ref.is_array()) {
            err.code = JsonErrorCode::ExpectedArray;
            err.detail.assign("expected array");
            return false;
        }
        out.elements = ref.elements();
        return true;
    }
};

template <>
struct JsonCodec<engrave::Fraction> {
    static constexpr auto json_kind_mask = JsonKindMask::String | JsonKindMask::Number;

    static inline bool read_dom(JsonRef ref, engrave::Fraction &out, JsonDecodeError &err) {
        if (const auto n = ref.try_int<i64>()) {
            out = {*n, 1};
            return true;
        }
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

    static inline void write(JsonWriter &w, engrave::Fraction f) { w.write_string(music::api::detail::format_fraction(f).view()); }

    static inline Json write_dom(engrave::Fraction f) { return Json(music::api::detail::format_fraction(f)); }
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

    static inline bool read_dom(JsonRef ref, music::api::detail::WireFilename &out, JsonDecodeError &err) {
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
    static constexpr auto json_kind_mask = JsonKindMask::String | JsonKindMask::Number;

    static inline bool read_dom(JsonRef ref, music::api::detail::WireRevision &out, JsonDecodeError &err) {
        if (const auto n = ref.try_int<u64>()) {
            out.value = *n;
            return true;
        }
        const auto s = ref.try_str();
        const auto rev = s ? music::api::detail::canonical_decimal<u64>(*s) : nullopt;
        if (!rev) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail.assign("invalid revision; expected a nonnegative integer or canonical unsigned decimal string");
            return false;
        }
        out.value = *rev;
        return true;
    }
};

template <>
struct JsonCodec<music::api::detail::WireBitDepth> {
    static constexpr auto json_kind_mask = JsonKindMask::String | JsonKindMask::Number;

    static inline bool read_dom(JsonRef ref, music::api::detail::WireBitDepth &out, JsonDecodeError &err) {
        if (const auto s = ref.try_str()) {
            if (*s == "float32") {
                out.value = 0;
                return true;
            }
            if (*s == "16") {
                out.value = 16;
                return true;
            }
            if (*s == "24") {
                out.value = 24;
                return true;
            }
            if (*s == "32") {
                out.value = 32;
                return true;
            }
        } else if (const auto n = ref.try_int<i32>()) {
            if (*n == 16 || *n == 24 || *n == 32) {
                out.value = *n;
                return true;
            }
        }
        err.code = JsonErrorCode::ConstraintViolated;
        err.detail.assign("invalid bit depth; expected float32, 16, 24 or 32");
        return false;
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

// Use the engine's grace tokens for both decoding and schema choices.
template <>
struct JsonEnum<engrave::GraceKind> {
    using G = engrave::GraceKind;
    static constexpr Array<Pair<StrView, G>, 8> table = engrave::grace_kind_tokens;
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
struct JsonEnum<engrave::MutationClass> {
    using M = engrave::MutationClass;
    static constexpr Array<Pair<StrView, M>, 5> table{{
        {"independent", M::INDEPENDENT},
        {"style_override", M::STYLE_OVERRIDE},
        {"structural", M::STRUCTURAL},
        {"derived", M::DERIVED},
        {"encoded", M::ENCODED},
    }};
};

template <>
struct JsonMeta<engrave::PropInfo> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonEnum<engrave::MarkScope> {
    using S = engrave::MarkScope;
    static constexpr Array<Pair<StrView, S>, 4> table{{
        {"system", S::SYSTEM},
        {"instrument", S::INSTRUMENT},
        {"staff", S::STAFF},
        {"voice", S::VOICE},
    }};
};

template <>
struct JsonEnum<engrave::Reason> {
    using R = engrave::Reason;
    static constexpr Array<Pair<StrView, R>, 24> table{{
        {"none", R::NONE},
        {"index_out_of_range", R::INDEX_OUT_OF_RANGE},
        {"note_selector_required", R::NOTE_SELECTOR_REQUIRED},
        {"phrase_syntax", R::PHRASE_SYNTAX},
        {"phrase_overlap", R::PHRASE_OVERLAP},
        {"measure_repeat_unwritable", R::MEASURE_REPEAT_UNWRITABLE},
        {"mark_field", R::MARK_FIELD},
        {"mark_token", R::MARK_TOKEN},
        {"repeat_barline_via_mark", R::REPEAT_BARLINE_VIA_MARK},
        {"property_unknown", R::PROPERTY_UNKNOWN},
        {"property_not_on_type", R::PROPERTY_NOT_ON_TYPE},
        {"property_structural", R::PROPERTY_STRUCTURAL},
        {"property_derived", R::PROPERTY_DERIVED},
        {"property_encoded", R::PROPERTY_ENCODED},
        {"value_kind", R::VALUE_KIND},
        {"value_token", R::VALUE_TOKEN},
        {"value_range", R::VALUE_RANGE},
        {"tuplet_boundary", R::TUPLET_BOUNDARY},
        {"unrepresentable_time", R::UNREPRESENTABLE_TIME},
        {"stale_segment", R::STALE_SEGMENT},
        {"export_lossy_refused", R::EXPORT_LOSSY_REFUSED},
        {"asset_unknown", R::ASSET_UNKNOWN},
        {"asset_no_default", R::ASSET_NO_DEFAULT},
        {"lock_conflict", R::LOCK_CONFLICT},
    }};
};

template <>
struct JsonEnum<engrave::IndexRange::Kind> {
    using K = engrave::IndexRange::Kind;
    static constexpr Array<Pair<StrView, K>, 6> table{{
        {"measure", K::MEASURE},
        {"staff", K::STAFF},
        {"voice", K::VOICE},
        {"note", K::NOTE},
        {"element", K::ELEMENT},
        {"page", K::PAGE},
    }};
};

template <>
struct JsonEnum<engrave::LockConflictKind> {
    using K = engrave::LockConflictKind;
    static constexpr Array<Pair<StrView, K>, 6> table{{
        {"line_break_removed", K::LINE_BREAK_REMOVED},
        {"no_break_removed", K::NO_BREAK_REMOVED},
        {"page_break_moved", K::PAGE_BREAK_MOVED},
        {"section_break_moved", K::SECTION_BREAK_MOVED},
        {"mmrest_split", K::MMREST_SPLIT},
        {"existing_lock_overlap", K::EXISTING_LOCK_OVERLAP},
    }};
};

template <>
struct JsonEnum<engrave::DriftKind> {
    using K = engrave::DriftKind;
    static constexpr Array<Pair<StrView, K>, 7> table{{
        {"system_boundary_moved", K::SYSTEM_BOUNDARY_MOVED},
        {"page_boundary_moved", K::PAGE_BOUNDARY_MOVED},
        {"spanner_span_shifted", K::SPANNER_SPAN_SHIFTED},
        {"beam_span_shifted", K::BEAM_SPAN_SHIFTED},
        {"direction_flipped", K::DIRECTION_FLIPPED},
        {"override_dormant", K::OVERRIDE_DORMANT},
        {"mmrest_regrouped", K::MMREST_REGROUPED},
    }};
};

template <>
struct JsonEnum<engrave::LintRule> {
    using K = engrave::LintRule;
    static constexpr Array<Pair<StrView, K>, 6> table{{
        {"visible_rest_in_empty_voice", K::VISIBLE_REST_IN_EMPTY_VOICE},
        {"chord_symbol_unparsed", K::CHORD_SYMBOL_UNPARSED},
        {"chord_symbol_duplicate", K::CHORD_SYMBOL_DUPLICATE},
        {"audio_clipping", K::AUDIO_CLIPPING},
        {"one_bar_system", K::ONE_BAR_SYSTEM},
        {"dynamic_hairpin_collision", K::DYNAMIC_HAIRPIN_COLLISION},
    }};
};

template <>
struct JsonEnum<engrave::ArchiveAction> {
    using K = engrave::ArchiveAction;
    static constexpr Array<Pair<StrView, K>, 5> table{{
        {"PRESERVED", K::PRESERVED},
        {"PATCHED", K::PATCHED},
        {"REGENERATED", K::REGENERATED},
        {"DROPPED_STALE", K::DROPPED_STALE},
        {"DROPPED_ORPHAN", K::DROPPED_ORPHAN},
    }};
};

template <>
struct JsonMeta<engrave::ArchiveMemberReport> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonEnum<engrave::LockSystems::Mode> {
    using M = engrave::LockSystems::Mode;
    static constexpr Array<Pair<StrView, M>, 2> table{{{"current_layout", M::CURRENT_LAYOUT}, {"explicit", M::EXPLICIT}}};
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
                                               json_field(&engrave::ExportWarning::object, json_key("object")),
                                               json_field(&engrave::ExportWarning::peak_dbfs, json_key("peak_dbfs")),
                                               json_field(&engrave::ExportWarning::clipped_samples, json_key("clipped_samples")));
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

static_assert(
    [] {
        using F = music::api::detail::ExportFormatWire;
        for (const auto &[name, format] : JsonEnum<F>::table) {
            usize matches = 0;
            for (const auto &group : music::api::detail::export_formats::groups) {
                for (const auto candidate : group.formats) {
                    if (candidate == format) ++matches;
                }
            }
            if (matches != 1) return false;
        }
        return true;
    }(),
    "every export format must have exactly one capability group");

template <>
struct JsonCodec<music::api::detail::ExportFormatWire> : music::api::detail::WireEnumCodec<music::api::detail::ExportFormatWire> {};

template <>
struct JsonMeta<music::api::PartSelectorWire> {
    static constexpr bool by_kind = true;
};

template <>
struct JsonMeta<music::api::AssetSelectorWire> {
    static constexpr bool by_kind = true;
};

template <>
struct JsonMeta<music::api::MixWire> {
    using T = music::api::MixWire;
    static constexpr auto fields =
        json_fields(json_field(&T::volume_db, json_range(-120.0, 24.0)), json_field(&T::balance, json_range(-1.0, 1.0)));
};

template <>
struct JsonMeta<music::api::TrackWire> {
    using T = music::api::TrackWire;
    static constexpr auto fields = json_fields(
        json_field(&T::part, music::api::detail::part_check), json_field(&T::instrument_id, json_max_chars(music::api::text_max_chars)),
        json_field(&T::volume_db, json_range(-120.0, 24.0)), json_field(&T::balance, json_range(-1.0, 1.0)),
        json_field(&T::soundfont, music::api::detail::asset_check));
};

template <>
struct JsonMeta<music::api::MixTrackWire> {
    using T = music::api::MixTrackWire;
    static constexpr auto fields =
        json_fields(json_field(&T::instrument_id, json_max_chars(music::api::text_max_chars)),
                    json_field(&T::volume_db, json_range(-120.0, 24.0)), json_field(&T::balance, json_range(-1.0, 1.0)));
};

template <>
struct JsonMeta<music::api::PhraseLaneWire> {
    using T = music::api::PhraseLaneWire;
    static constexpr auto fields =
        json_fields(json_field(&T::staff, json_range(1, music::max_i32)), json_field(&T::voice, json_range(1, music::api::max_voices)),
                    json_field(&T::content, json_max_chars(music::api::long_text_max_chars)));
};

template <>
struct JsonMeta<music::api::detail::ExportOptionsWire> {
    using T = music::api::detail::ExportOptionsWire;
    static constexpr auto fields =
        json_fields(json_field(&T::native_version, json_max_chars(music::api::text_max_chars)),
                    json_field(&T::first_page, json_range(1, music::max_i32)), json_field(&T::last_page, json_range(1, music::max_i32)),
                    json_field(&T::dpi, json_range(36, 1200)), json_field(&T::bitrate_kbps, json_range(0, 512)),
                    json_field(&T::master_volume_db, json_range(-120.0, 24.0)), json_field(&T::master_balance, json_range(-1.0, 1.0)),
                    json_field(&T::reverb_send, json_range(0.0, 1.0)), json_field(&T::sample_rate, json_range(1, 384000)));
};

template <>
struct JsonMeta<music::api::detail::ScoreExportWire> {
    using T = music::api::detail::ScoreExportWire;
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)),
                                               json_field(&T::path, music::api::detail::filename_check));
};

template <>
struct JsonMeta<music::api::detail::QueryFilterWire> {
    using T = music::api::detail::QueryFilterWire;
    static constexpr auto fields = json_fields(json_field(&T::measure, json_range(1, music::max_i32)),
                                               json_field(&T::count, json_range(1, music::api::window_max_measures)),
                                               json_field(&T::limit, json_range(usize{1}, music::api::query_max_results)),
                                               json_field(&T::cursor, json_range(usize{0}, music::api::query_max_results)));

    static inline bool validate(const T &v, JsonDecodeError &err) {
        if ((v.measure.has_value() || v.count.has_value()) && (v.from_measure.has_value() || v.to_measure.has_value())) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("measure");
            err.detail.assign("mixed selectors; expected either measure numbers or EIDs");
            return false;
        }
        if ((v.from_offset.has_value() || v.to_offset.has_value()) && (v.from_tick.has_value() || v.to_tick.has_value())) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign(v.from_offset.has_value() ? "from_offset" : "to_offset");
            err.detail.assign("mixed windows; expected either bar offsets or score ticks");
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
    static constexpr Pair<StrView, StrView> const_tag{"kind", "page"};
    static constexpr auto fields = json_fields(json_field(&T::index, json_range(1, music::max_i32)));
};

template <>
struct JsonMeta<music::api::detail::SystemAddressWire> {
    using T = music::api::detail::SystemAddressWire;
    static constexpr Pair<StrView, StrView> const_tag{"kind", "system"};
    static constexpr auto fields =
        json_fields(json_field(&T::page, json_range(1, music::max_i32)), json_field(&T::index, json_range(1, music::max_i32)));
};

template <>
struct JsonMeta<music::api::detail::SpannerSegmentAddressWire> {
    using T = music::api::detail::SpannerSegmentAddressWire;
    static constexpr Pair<StrView, StrView> const_tag{"kind", "spanner_segment"};
    static constexpr auto fields = json_fields(json_field(&T::index, json_range(1, music::max_i32)));
};

template <>
struct JsonMeta<music::api::detail::AddressWire> {
    static constexpr auto tag = json_tag("kind", Array<StrView, 4>{"segment", "page", "system", "spanner_segment"});
};

template <>
struct JsonMeta<music::api::detail::ElementAtWire> {
    using T = music::api::detail::ElementAtWire;
    static constexpr auto fields = json_fields(
        json_field(&T::measure, json_range(1, music::max_i32)), json_field(&T::staff, json_range(1, music::max_i32)),
        json_field(&T::part, json_range(1, music::max_i32)), json_field(&T::voice, json_range(1, music::api::max_voices)),
        json_field(&T::note, json_range(1, music::max_i32)), json_field(&T::type, json_max_chars(music::api::segment_kind_max_chars)),
        json_field(&T::index, json_range(1, music::max_i32)));

    static inline bool validate(const T &v, JsonDecodeError &err) {
        const bool part = v.part || v.has_type("part");
        const bool staff = v.has_type("staff");
        const bool measure = v.has_type("measure");
        if (part || staff || measure) {
            const bool valid = part  ? v.part && (!v.type || v.has_type("part")) && !v.measure && !v.staff :
                               staff ? v.staff && !v.measure :
                                       v.measure && !v.staff;
            if (!valid || v.index || v.note || v.pitch || v.offset || v.voice) {
                err.code = JsonErrorCode::ConstraintViolated;
                err.detail.assign("expected {part}, {staff,type:'Staff'} or {measure,type:'Measure'} without onset fields");
                return false;
            }
        } else if (!v.measure) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("measure");
            err.detail.assign("missing field; expected a 1-based measure number");
            return false;
        }
        if (v.note.has_value() && v.pitch.has_value()) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("pitch");
            err.detail.assign("conflicting note selectors; expected either note or pitch");
            return false;
        }
        return true;
    }
};

template <>
struct JsonMeta<music::api::detail::PitchWire> {
    static constexpr bool by_kind = true;
};

template <>
struct JsonMeta<music::api::detail::AuthoredTargetWire> {
    using T = music::api::detail::AuthoredTargetWire;
    static constexpr auto fields =
        json_fields(json_field(&T::role, json_max_chars(music::api::segment_kind_max_chars)),
                    json_field(&T::ordinal, json_range(1, music::max_i32)), json_field(&T::subordinal, json_range(1, music::max_i32)));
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
    static constexpr auto fields = json_fields(json_field(&T::pitch, json_range(0, 127)), json_field(&T::tpc, json_range(-8, 40)));
};

template <>
struct JsonMeta<music::api::detail::NamedPropWire> {
    using T = music::api::detail::NamedPropWire;
    static constexpr auto fields = json_fields(json_field(&T::name, json_max_chars(music::api::text_max_chars)));
};

template <>
struct JsonEnum<music::api::detail::args_wire::QueryMode> {
    using M = music::api::detail::args_wire::QueryMode;
    static constexpr Array<Pair<StrView, M>, 4> table{{
        {"elements", M::ELEMENTS},
        {"properties", M::PROPERTIES},
        {"audio_mix", M::AUDIO_MIX},
        {"lint", M::LINT},
    }};
};

template <>
struct JsonEnum<music::api::detail::args_wire::LayoutMode> {
    using M = music::api::detail::args_wire::LayoutMode;
    static constexpr Array<Pair<StrView, M>, 4> table{{
        {"pages", M::PAGES},
        {"boxes", M::BOXES},
        {"lint", M::LINT},
        {"drift", M::DRIFT},
    }};
};

template <>
struct JsonEnum<music::api::detail::args_wire::ReadFormat> {
    using F = music::api::detail::args_wire::ReadFormat;
    static constexpr Array<Pair<StrView, F>, 3> table{{{"text", F::TEXT}, {"events", F::EVENTS}, {"both", F::BOTH}}};
};

template <>
struct JsonCodec<music::api::detail::args_wire::ReadFormat> : music::api::detail::WireEnumCodec<music::api::detail::args_wire::ReadFormat> {
};

template <>
struct JsonCodec<music::api::detail::args_wire::LayoutMode> : music::api::detail::WireEnumCodec<music::api::detail::args_wire::LayoutMode> {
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
struct JsonEnum<music::api::detail::args_wire::CheckpointAction> {
    using A = music::api::detail::args_wire::CheckpointAction;
    static constexpr Array<Pair<StrView, A>, 4> table{{
        {"save", A::SAVE},
        {"restore", A::RESTORE},
        {"drop", A::DROP},
        {"list", A::LIST},
    }};
};

template <>
struct JsonCodec<music::api::detail::args_wire::CheckpointAction>
    : music::api::detail::WireEnumCodec<music::api::detail::args_wire::CheckpointAction> {};

template <>
struct JsonEnum<engrave::PitchDomain> {
    static constexpr Array<Pair<StrView, engrave::PitchDomain>, 2> table{{
        {"concert", engrave::PitchDomain::Concert},
        {"written", engrave::PitchDomain::Written},
    }};
};

template <>
struct JsonCodec<engrave::PitchDomain> : music::api::detail::WireEnumCodec<engrave::PitchDomain> {};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreOpenArgs> {
    using T = music::api::detail::args_wire::ScoreOpenArgs;
    static constexpr auto fields = json_fields(json_field(&T::path, music::api::detail::filename_check),
                                               json_field(&T::data, json_max_chars(music::api::base64_max_chars)),
                                               json_field(&T::filename_hint, music::api::detail::filename_check));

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
    static constexpr auto fields =
        json_fields(json_field(&T::template_id, json_max_chars(music::api::text_max_chars)),
                    json_field(&T::template_path, music::api::detail::filename_check),
                    json_field(&T::title, json_max_chars(music::api::text_max_chars), music::api::detail::xml_text_check),
                    json_field(&T::subtitle, json_max_chars(music::api::text_max_chars), music::api::detail::xml_text_check),
                    json_field(&T::composer, json_max_chars(music::api::text_max_chars), music::api::detail::xml_text_check),
                    json_field(&T::lyricist, json_max_chars(music::api::text_max_chars), music::api::detail::xml_text_check),
                    json_field(&T::key, json_range(-7, 7)), json_field(&T::measures, json_range(1, 1024)));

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
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)));
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreQueryArgs> {
    using T = music::api::detail::args_wire::ScoreQueryArgs;
    using M = music::api::detail::args_wire::QueryMode;
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)));

    static inline bool validate(const T &v, JsonDecodeError &err) {
        if (v.mode == M::PROPERTIES && !v.target.has_value()) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("target");
            err.detail.assign("missing field; expected an EID, selector or address");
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
        if (v.excerpt && v.mode == M::PROPERTIES) return reject_for_mode("excerpt");
        return true;
    }
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreLayoutArgs> {
    using T = music::api::detail::args_wire::ScoreLayoutArgs;
    using M = music::api::detail::args_wire::LayoutMode;
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)),
                                               json_field(&T::checkpoint, json_max_chars(music::api::text_max_chars)));

    static inline bool validate(const T &v, JsonDecodeError &err) {
        if (v.checkpoint.has_value() != (v.mode == M::DRIFT)) {
            err.path.assign("checkpoint");
            err.detail.assign("expected checkpoint only for drift");
        } else if (v.query && v.mode != M::BOXES) {
            err.path.assign("query");
            err.detail.assign("expected query only for boxes");
        } else {
            return true;
        }
        err.code = JsonErrorCode::ConstraintViolated;
        return false;
    }
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreReadMusicArgs> {
    using T = music::api::detail::args_wire::ScoreReadMusicArgs;
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)),
                                               json_field(&T::measure, json_range(1, music::max_i32)),
                                               json_field(&T::count, json_range(1, music::api::window_max_measures)));
};

template <>
struct JsonMeta<music::api::detail::args_wire::ScoreEditArgs> {
    using T = music::api::detail::args_wire::ScoreEditArgs;
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)));
};

template <>
struct JsonMeta<music::api::detail::args_wire::RuntimeInfoArgs> {
    using T = music::api::detail::args_wire::RuntimeInfoArgs;
    using S = music::api::detail::args_wire::RuntimeScope;
    static constexpr auto fields = json_fields(json_field(&T::query, json_max_chars(music::api::text_max_chars)),
                                               json_field(&T::type, json_max_chars(music::api::text_max_chars)),
                                               json_field(&T::op, json_max_chars(music::api::text_max_chars)));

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
        if (v.query.has_value() && (v.scope.value_or(S::OVERVIEW) == S::OVERVIEW || v.scope == S::TYPE)) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("query");
            err.detail.assign("invalid selector; expected scope instruments, styles, types, templates or ops");
            return false;
        }
        return true;
    }
};

template <>
struct JsonMeta<music::api::detail::args_wire::CheckpointArgs> {
    using T = music::api::detail::args_wire::CheckpointArgs;
    using A = music::api::detail::args_wire::CheckpointAction;
    static constexpr auto fields = json_fields(json_field(&T::document, json_max_chars(music::api::document_max_chars)),
                                               json_field(&T::name, json_max_chars(music::api::text_max_chars)));

    static inline bool validate(const T &v, JsonDecodeError &err) {
        if (v.action == A::LIST) {
            if (v.name.has_value()) {
                err.code = JsonErrorCode::ConstraintViolated;
                err.path.assign("name");
                err.detail.assign("invalid for action; expected name only for save, restore or drop");
                return false;
            }
            return true;
        }
        if (!v.name.has_value()) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.path.assign("name");
            err.detail.assign("missing field; expected a checkpoint name");
            return false;
        }
        return true;
    }
};

template <>
struct JsonMeta<music::api::detail::args_wire::RuntimeConfigureArgs> {
    using T = music::api::detail::args_wire::RuntimeConfigureArgs;

    static inline bool validate(const T &v, JsonDecodeError &err) {
        if (!v.add_font.has_value() && !v.soundfonts.has_value()) {
            err.code = JsonErrorCode::ConstraintViolated;
            err.detail.assign("empty configuration; expected add_font or soundfonts");
            return false;
        }
        return true;
    }
};

} // namespace loia
