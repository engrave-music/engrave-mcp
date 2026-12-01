#include "api_json.h"

#include <cassert>
#include <charconv>
#include <cstdint>

#include <base/algo.h>
#include <base/array.h>
#include <base/fmt.h>
#include <base/json_reflect.h>
#include <base/traits.h>
#include <base/utility.h>
#include <engrave/fs.h>

#include "api_json_internal.h"

namespace music::api::json_wire {

struct StaffWire {
    engrave::ElementId id{};
    i32 staff = 0;
    i32 part = 0;
    base::String group{};
    i32 lines = 0;
    bool invisible = false;
};

struct PartWire {
    engrave::ElementId id{};
    base::String name{};
    base::String instrument_id{};
    base::Vec<StaffWire> staves{};
};

struct MeasureWire {
    engrave::ElementId id{};
    i32 measure = 0;
    engrave::Fraction tick{};
    engrave::Fraction duration{};
};

struct SignatureWire {
    base::String type{};
    engrave::Fraction tick{};
    base::Optional<i64> staff{};
    base::Optional<base::String> timesig{};
    i32 key = 0;
    double bpm = 0;
    base::String text{};
    base::Optional<engrave::ElementId> id{};
};

struct ExcerptWire {
    engrave::ElementId id{};
    base::String name{};
    base::Optional<i32> pages{};
};

struct OutlineWire {
    base::String title{};
    base::String subtitle{};
    base::String composer{};
    base::String poet{};
    base::String timesig{};
    base::String mscore_version{};
    i32 file_version = 0;
    base::Optional<i32> pages{};
    i32 measure_count = 0;
    i32 key = 0;
    double duration = 0;
    base::Vec<PartWire> parts{};
    base::Vec<MeasureWire> measures{};
    base::Vec<SignatureWire> signatures{};
    base::Vec<ExcerptWire> excerpts{};
};

struct ElementInfoWire {
    engrave::ElementId id{};
    base::String type{};
    engrave::ScoreSel score{};
    base::Optional<engrave::ElementId> measure{};
    base::Optional<i64> measure_number{};
    base::Optional<i64> staff{};
    base::Optional<i64> voice{};
    engrave::Fraction tick{};
    engrave::Fraction duration{};
    base::Optional<engrave::ElementId> parent{};
    base::Vec<engrave::ElementId> links{};
    base::Optional<engrave::LayoutBox> box{};
    base::Vec<engrave::PropertyRead> props{};
};

struct QueryResultWire {
    base::Vec<ElementInfoWire> elements{};
    usize total = 0;
    base::Optional<usize> next_cursor{};
};

struct OpResultWire {
    base::Vec<base::Optional<engrave::ElementId>> created{};
};

struct EditResultWire {
    base::String revision{};
    usize applied = 0;
    base::Vec<OpResultWire> ops{};
    base::Vec<engrave::ElementId> created{};
    base::Vec<engrave::ElementId> removed{};
    base::Vec<engrave::ElementId> replaced{};
    base::Vec<engrave::Diagnostic> diagnostics{};
};

struct TemplateInfoWire {
    base::String id{};
    base::String title{};
    base::String category{};
    base::String path{};
};

struct CapabilitiesWire {
    base::String engine_version{};
    base::Vec<engrave::Format> import_formats{};
    base::Vec<engrave::Format> export_formats{};
    base::Vec<engrave::RenderFormat> render_formats{};
    base::Vec<engrave::AudioFormat> audio_formats{};
    base::Vec<base::String> soundfonts{};
    i32 audio_sample_rate = 0;
};

struct ErrorBodyWire {
    base::String code{};
    base::String message{};
    base::Optional<usize> op_index{};
    base::Optional<u64> applied{};
    base::Optional<bool> poisoned{};
    base::Optional<base::String> document{};
    base::Optional<base::String> current_revision{};
    base::Optional<base::String> revision{};
    base::Optional<base::Vec<engrave::ElementId>> created{};
    base::Optional<base::Vec<engrave::ElementId>> removed{};
    base::Optional<base::Vec<engrave::ElementId>> replaced{};
    base::Optional<base::Vec<engrave::Diagnostic>> diagnostics{};
    base::Optional<base::Vec<base::String>> published_artifacts{};
    base::Optional<base::Vec<engrave::ExportWarning>> export_warnings{};
};

} // namespace music::api::json_wire

namespace base {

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
struct JsonMeta<music::api::json_wire::StaffWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<music::api::json_wire::PartWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<music::api::json_wire::MeasureWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<music::api::json_wire::SignatureWire> {
    using T = music::api::json_wire::SignatureWire;
    static constexpr auto order = JsonFieldOrder::Sorted;
    static constexpr auto fields = json_fields(json_field(&T::staff, json_emit_null), json_field(&T::timesig, json_emit_null));
};

template <>
struct JsonMeta<music::api::json_wire::ExcerptWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
    static constexpr bool emit_null_optionals = true;
};

template <>
struct JsonMeta<music::api::json_wire::OutlineWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
    static constexpr bool emit_null_optionals = true;
};

template <>
struct JsonMeta<music::api::json_wire::ElementInfoWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
    static constexpr bool emit_null_optionals = true;
};

template <>
struct JsonMeta<music::api::json_wire::QueryResultWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
    static constexpr bool emit_null_optionals = true;
};

template <>
struct JsonMeta<music::api::json_wire::OpResultWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<music::api::json_wire::EditResultWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<music::api::json_wire::TemplateInfoWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<music::api::json_wire::CapabilitiesWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<music::api::json_wire::ErrorBodyWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

} // namespace base

namespace music::api {

namespace {
using detail::invalid_error;

base::StrView value_kind_name(engrave::ValueKind k) noexcept {
    for (const auto &[name, val] : base::JsonEnum<engrave::ValueKind>::table) {
        if (val == k) return name;
    }
    assert(false);
    base::unreachable();
}
} // namespace

namespace detail {

base::StrView grace_kind_name(engrave::GraceKind kind) {
    using enum engrave::GraceKind;
    switch (kind) {
        case Appoggiatura: return "appog";
        case Acciaccatura: return "acciac";
        case Grace4: return "grace4";
        case Grace8After: return "after8";
        case Grace16: return "grace16";
        case Grace16After: return "after16";
        case Grace32: return "grace32";
        case Grace32After: return "after32";
    }
    assert(false);
    base::unreachable();
}

base::Optional<engrave::GraceKind> grace_kind(base::StrView name) {
    using enum engrave::GraceKind;
    for (const auto kind : {Appoggiatura, Acciaccatura, Grace4, Grace8After, Grace16, Grace16After, Grace32, Grace32After}) {
        if (name == grace_kind_name(kind)) return kind;
    }
    return base::nullopt;
}

Result<void> validate_xml_text(base::StrView value) {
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

Result<i64> signed_decimal(base::StrView s) {
    i64 n{};
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
    if (ec != std::errc{} || end != s.data() + s.size() || base::format("{}", n) != s) {
        return base::Unexpected(invalid_error("integer is not a canonical int64 decimal"));
    }
    return n;
}

Result<engrave::ElementId> eid(const Json &j) {
    const auto s = j.try_str();
    if (!s) return base::Unexpected(invalid_error("invalid canonical element id"));
    auto id = engrave::element_id_from_string(*s);
    if (!id || engrave::to_string(*id) != *s) return base::Unexpected(invalid_error("invalid canonical element id"));
    return *id;
}

Result<engrave::Fraction> fraction(const Json &j) {
    const auto s = j.try_str();
    if (!s) return base::Unexpected(invalid_error("expected an exact fraction string"));
    if (*s == "0") return engrave::Fraction{0, 1};
    const auto slash = s->find('/');
    if (slash == base::StrView::npos) return base::Unexpected(invalid_error("expected numerator/denominator"));
    auto n = signed_decimal(s->substr(0, slash));
    if (!n) return base::Unexpected(base::move(n.error()));
    auto d = signed_decimal(s->substr(slash + 1));
    if (!d) return base::Unexpected(base::move(d.error()));
    if (*d <= 0) return base::Unexpected(invalid_error("fraction denominator must be positive"));
    return engrave::Fraction{*n, *d};
}

Result<engrave::ScoreSel> score(const Json &j) {
    const Json *excerpt = j.find("excerpt");
    if (!excerpt) return engrave::ScoreSel{base::nullopt};
    auto ex = eid(*excerpt);
    if (!ex) return base::Unexpected(base::move(ex.error()));
    return engrave::ScoreSel{*ex};
}

bool is_relative_position(const Json &j) { return j.is_object() && !j.contains("kind") && !j.contains("from_op"); }

Result<engrave::RelativePosition> relative_position(const Json &j) {
    if (!is_relative_position(j)) {
        return base::Unexpected(invalid_error("expected {measure, staff?, voice?, offset?}"));
    }
    auto parsed = base::from_json_dom<RelativePositionWire>(j);
    if (!parsed) return base::Unexpected(decode_error(parsed.error()));
    const auto &w = *parsed;
    // The wire ordinals are 1-based and validated positive; the engine counts from 0.
    return engrave::RelativePosition{{w.measure - 1},
                                     (w.staff.has_value() ? w.staff.value() : 1) - 1,
                                     (w.voice.has_value() ? w.voice.value() : 1) - 1,
                                     w.offset.has_value() ? w.offset.value() : engrave::Fraction{0, 1}};
}

Result<engrave::EditAddress> edit_address(const Json &j) {
    if (is_relative_position(j)) {
        auto position = relative_position(j);
        if (!position) return base::Unexpected(base::move(position.error()));
        return *position;
    }
    auto explicit_address = address(j);
    if (!explicit_address) return base::Unexpected(base::move(explicit_address.error()));
    return *explicit_address;
}

Result<engrave::Address> address(const Json &j) {
    if (!j.is_object() || !j.contains("kind")) return base::Unexpected(invalid_error("missing address kind"));
    auto parsed = base::from_json_dom<AddressWire>(j);
    if (!parsed) return base::Unexpected(decode_error(parsed.error()));
    return std::visit(
        [](auto &&w) -> engrave::Address {
            using T = base::decay_t<decltype(w)>;
            if constexpr (base::SameAs<T, SegmentAddressWire>) {
                return engrave::SegmentAddress{w.measure, w.staff - 1, w.voice - 1, w.tick, base::move(w.segment_kind)};
            } else if constexpr (base::SameAs<T, PageAddressWire>) {
                engrave::ScoreSel sel{w.excerpt.has_value() ? base::Optional(w.excerpt.value()) : base::nullopt};
                return engrave::PageAddress{sel, w.index};
            } else if constexpr (base::SameAs<T, SystemAddressWire>) {
                engrave::ScoreSel sel{w.excerpt.has_value() ? base::Optional(w.excerpt.value()) : base::nullopt};
                return engrave::SystemAddress{sel, w.page, w.index};
            } else {
                return engrave::SpannerSegmentAddress{w.spanner, w.index};
            }
        },
        base::move(*parsed));
}

Result<engrave::Ref> ref(const Json &j, bool allow_op, usize before) {
    if (j.is_string()) {
        auto id = eid(j);
        if (!id) return base::Unexpected(base::move(id.error()));
        return *id;
    }
    if (j.is_object() && j.contains("kind")) {
        auto addr = address(j);
        if (!addr) return base::Unexpected(base::move(addr.error()));
        return *addr;
    }
    if (j.is_object() && j.contains("from_op") && allow_op) {
        auto parsed = base::from_json_dom<OpRefWire>(j);
        if (!parsed) return base::Unexpected(decode_error(parsed.error()));
        const auto op = static_cast<usize>(parsed->from_op);
        if (op >= before) return base::Unexpected(invalid_error("OpRef must refer to an earlier operation"));
        return engrave::OpRef{op, static_cast<usize>(parsed->item)};
    }
    return base::Unexpected(invalid_error("OpRef is only valid in an edit batch"));
}

Result<engrave::Value> value(const Json &j, engrave::ValueKind type, base::StrView path) {
    using namespace engrave;
    if (j.is_null()) return Value{std::monostate{}};
    switch (type) {
        case ValueKind::BOOL:
            if (const auto b = j.try_bool()) return Value{*b};
            break;
        case ValueKind::INT:
            if (const auto n = j.try_int<i64>()) return Value{*n};
            break;
        case ValueKind::REAL:
            if (const auto d = j.try_f64()) return Value{*d};
            break;
        case ValueKind::STRING:
        case ValueKind::ENUM:
            if (const auto s = j.try_str()) {
                if (!validate_xml_text(*s)) break;
                return type == ValueKind::ENUM ? Value{Enum{base::String(*s)}} : Value{base::String(*s)};
            }
            break;
        case ValueKind::FRACTION:
            if (auto f = fraction(j)) return Value{*f};
            break;
        case ValueKind::POINT:
            if (auto p = base::from_json_dom<Point>(j)) return Value{*p};
            break;
        case ValueKind::SIZE:
            if (auto sz = base::from_json_dom<Size>(j)) return Value{*sz};
            break;
        case ValueKind::COLOR:
            if (auto c = base::from_json_dom<Color>(j)) return Value{*c};
            break;
        case ValueKind::INT_LIST:
            if (j.is_array()) {
                const auto elems = j.elements();
                base::Vec<i64> ns;
                ns.reserve(elems.size());
                bool ok = true;
                for (const auto &n : elems) {
                    const auto v = n.try_int<i64>();
                    if (!v) {
                        ok = false;
                        break;
                    }
                    ns.push_back(*v);
                }
                if (ok) return Value{base::move(ns)};
            }
            break;
        case ValueKind::OPAQUE: break;
    }
    return base::Unexpected(invalid_error(base::format("{}: incompatible value; expected {}", path, value_kind_name(type))));
}

Result<base::String> path(const Json &j) {
    const auto s = j.try_str();
    if (!s) return base::Unexpected(invalid_error("path must be a string"));
    if (s->find('\0') != base::StrView::npos) return base::Unexpected(invalid_error("path contains a NUL byte"));
    if (!engrave::fs::is_valid_utf8(*s)) return base::Unexpected(invalid_error("path is not valid UTF-8"));
    return base::String(*s);
}

base::String path_text(base::StrView p) { return engrave::fs::to_generic(p); }

} // namespace detail

Result<u64> decode_revision(const Json &j) {
    const auto s = j.try_str();
    if (!s) return base::Unexpected(invalid_error("revision must be a decimal string"));
    u64 n{};
    const auto [end, ec] = std::from_chars(s->data(), s->data() + s->size(), n);
    if (ec != std::errc{} || end != s->data() + s->size() || base::format("{}", n) != *s) {
        return base::Unexpected(invalid_error("revision is not a canonical uint64 decimal"));
    }
    return n;
}

Result<engrave::ScoreSel> decode_score(const Json &j) { return detail::score(j); }

Result<engrave::Ref> decode_ref(const Json &j) { return detail::ref(j, false, ~usize(0)); }

Result<engrave::Query> decode_query(const Json &j) {
    auto parsed = base::from_json_dom<detail::QueryFilterWire>(j);
    if (!parsed) return base::Unexpected(detail::decode_error(parsed.error(), "query"));
    auto &w = *parsed;
    engrave::Query q;
    if (w.excerpt.has_value()) q.score.excerpt = w.excerpt.value();
    q.types.reserve(w.types.size());
    for (auto &t : w.types) q.types.push_back(base::move(t.value));
    if (w.first_measure.has_value()) q.first_measure = w.first_measure.value() - 1;
    if (w.measure_count.has_value()) q.measure_count = w.measure_count.value();
    if (w.from_measure.has_value()) q.from_measure = w.from_measure.value();
    if (w.to_measure.has_value()) q.to_measure = w.to_measure.value();
    q.staves.reserve(w.staves.size());
    for (const auto &s : w.staves) q.staves.push_back(s.value - 1);
    q.voices.reserve(w.voices.size());
    for (const auto &v : w.voices) q.voices.push_back(v.value - 1);
    if (w.from_tick.has_value()) q.from_tick = w.from_tick.value();
    if (w.to_tick.has_value()) q.to_tick = w.to_tick.value();
    q.props.reserve(w.props.size());
    for (auto &p : w.props) q.props.push_back(base::move(p.value));
    q.layout_boxes = w.layout_boxes;
    if (w.limit.has_value()) q.limit = w.limit.value();
    if (w.cursor.has_value()) q.cursor = w.cursor.value();
    return q;
}

Json encode(const engrave::Value &v) {
    return std::visit(
        [](const auto &x) -> Json {
            using T = base::decay_t<decltype(x)>;
            if constexpr (base::SameAs<T, std::monostate>) {
                return nullptr;
            } else if constexpr (base::SameAs<T, engrave::Enum>) {
                return Json(x.token);
            } else {
                return base::to_json_dom(x);
            }
        },
        v);
}

Json encode(const engrave::PropertyRead &p) { return base::to_json_dom(p); }

Json encode(const engrave::Diagnostic &d) { return base::to_json_dom(d); }

Json encode(const engrave::Outline &o) {
    json_wire::OutlineWire wire{
        .title = o.title,
        .subtitle = o.subtitle,
        .composer = o.composer,
        .poet = o.poet,
        .timesig = o.timesig,
        .mscore_version = o.mscore_version,
        .file_version = o.file_version,
        .pages = o.pages,
        .measure_count = o.measure_count,
        .key = o.key,
        .duration = o.duration,
    };
    wire.parts.reserve(o.parts.size());
    for (const auto &p : o.parts) {
        json_wire::PartWire pw{.id = p.id, .name = p.name, .instrument_id = p.instrument_id};
        pw.staves.reserve(p.staves.size());
        for (const auto &s : p.staves) {
            pw.staves.push_back({s.id, s.index + 1, s.part, s.group, s.lines, s.invisible});
        }
        wire.parts.push_back(base::move(pw));
    }
    wire.measures.reserve(o.measures.size());
    for (const auto &m : o.measures) {
        wire.measures.push_back({m.id, m.index + 1, m.tick, m.duration});
    }
    wire.signatures.reserve(o.signatures.size());
    for (const auto &s : o.signatures) {
        wire.signatures.push_back({
            .type = s.type,
            .tick = s.tick,
            .staff = detail::one_based_opt(s.staff),
            .timesig = s.timesig ? base::Optional(base::format("{}/{}", s.timesig->num, s.timesig->den)) : base::nullopt,
            .key = s.key,
            .bpm = s.bpm,
            .text = s.text,
            .id = s.id,
        });
    }
    wire.excerpts.reserve(o.excerpts.size());
    for (const auto &e : o.excerpts) {
        wire.excerpts.push_back({e.id, e.name, e.pages});
    }
    return base::to_json_dom(wire);
}

Json encode(const engrave::QueryResult &q) {
    json_wire::QueryResultWire wire{.total = q.total, .next_cursor = q.next_cursor};
    wire.elements.reserve(q.elements.size());
    for (const auto &e : q.elements) {
        wire.elements.push_back({
            .id = e.id,
            .type = e.type,
            .score = e.score,
            .measure = e.measure,
            .measure_number = detail::one_based_opt(e.measure_index),
            .staff = detail::one_based_opt(e.staff),
            .voice = detail::one_based_opt(e.voice),
            .tick = e.tick,
            .duration = e.duration,
            .parent = e.parent,
            .links = e.links,
            .box = e.box,
            .props = e.props,
        });
    }
    return base::to_json_dom(wire);
}

Json encode(const engrave::EditResult &r) {
    json_wire::EditResultWire wire{
        .revision = base::format("{}", r.revision),
        .applied = r.applied,
        .created = r.created,
        .removed = r.removed,
        .replaced = r.replaced,
        .diagnostics = r.diagnostics,
    };
    wire.ops.reserve(r.ops.size());
    for (const auto &o : r.ops) wire.ops.push_back({o.created});
    return base::to_json_dom(wire);
}

Json encode(const engrave::AudioTracks &a) { return base::to_json_dom(a); }

Json encode(const engrave::TypeInfo &t) { return base::to_json_dom(t); }

Json encode(const engrave::StyleInfo &s) { return base::to_json_dom(s); }

Json encode(const engrave::TemplateInfo &t) {
    return base::to_json_dom(json_wire::TemplateInfoWire{t.id, t.title, t.category, detail::path_text(t.path)});
}

Json encode(const engrave::Capabilities &c) {
    json_wire::CapabilitiesWire wire{
        .engine_version = c.engine_version,
        .import_formats = c.import_formats,
        .export_formats = c.export_formats,
        .render_formats = c.render_formats,
        .audio_formats = c.audio_formats,
        .audio_sample_rate = c.audio_sample_rate,
    };
    wire.soundfonts.reserve(c.soundfonts.size());
    for (const auto &p : c.soundfonts) wire.soundfonts.push_back(detail::path_text(p));
    return base::to_json_dom(wire);
}

Json encode(const base::Vec<engrave::ExportWarning> &warnings) { return base::to_json_dom(warnings); }

HostError api_error(const engrave::Error &e) {
    base::String message = e.message;
    if (const auto &p = e.position) {
        // The engine counts measures, staves and voices from 0; the wire counts from 1.
        base::StrView noun;
        switch (p->kind) {
            case engrave::PositionError::Kind::MEASURE: noun = "measure"; break;
            case engrave::PositionError::Kind::STAFF: noun = "staff"; break;
            case engrave::PositionError::Kind::VOICE: noun = "voice"; break;
        }
        message = base::format("{}: the score has no {} {} ({} available)", p->field, noun, static_cast<i64>(p->index) + 1, p->count);
    }
    if (e.poisoned && e.code != engrave::ErrorCode::POISONED) {
        if (!message.empty()) message += "; ";
        message += "document is poisoned: restore_checkpoint or reopen the file";
    }
    HostError result{base::String(engrave::to_string(e.code)), base::move(message), e.op_index};
    result.export_warnings = e.export_warnings;
    if (e.poisoned) result.poisoned = true;
    return result;
}

Json error_envelope(const HostError &e) {
    json_wire::ErrorBodyWire body{
        .code = e.code,
        .message = e.message,
        .op_index = e.op_index,
        .applied = e.applied ? base::Optional(static_cast<u64>(*e.applied)) : base::nullopt,
        .poisoned = e.poisoned,
        .document = e.document,
        .current_revision = e.current_revision ? base::Optional(base::format("{}", *e.current_revision)) : base::nullopt,
        .revision = e.revision ? base::Optional(base::format("{}", *e.revision)) : base::nullopt,
        .created = e.created,
        .removed = e.removed,
        .replaced = e.replaced,
    };
    if (!e.diagnostics.empty()) body.diagnostics = e.diagnostics;
    if (!e.published_artifacts.empty()) body.published_artifacts = e.published_artifacts;
    if (!e.export_warnings.empty()) body.export_warnings = e.export_warnings;
    return json_obj({{"ok", false}, {"error", base::to_json_dom(body)}});
}

} // namespace music::api
