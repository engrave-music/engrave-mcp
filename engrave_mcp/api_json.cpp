#include "api_json.h"

#include <cassert>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <numeric>
#include <utility>

#include <base/algo.h>
#include <base/fmt.h>
#include <base/traits.h>
#include <base/utility.h>
#include <engrave/fs.h>

#include "api_json_internal.h"

namespace music::api {

namespace {
using detail::invalid_error;

Json fraction_json(engrave::Fraction f, bool meter = false) {
    if (!meter) {
        if (!f.num) return Json("0");
        auto d = std::gcd(f.num, f.den);
        f.num /= d;
        f.den /= d;
    }
    return Json(to_std_sv(base::format("{}/{}", f.num, f.den)));
}

Json eid_json(const base::Optional<engrave::ElementId> &id) { return id ? Json(to_std_sv(engrave::to_string(*id))) : Json(nullptr); }

Json score_json(const engrave::ScoreSel &s) {
    return s.excerpt ? Json{{"excerpt", to_std_sv(engrave::to_string(*s.excerpt))}} : make_object<Json>();
}

template <class T, class F>
Json mapped(const base::Vec<T> &items, F f) {
    Json out = make_array<Json>();
    for (const auto &x : items) json_push(out, f(x));
    return out;
}

base::Vec<base::String> strings(const Json &array) {
    base::Vec<base::String> result;
    for (const auto &item : array.get_array()) result.push_back(json_string(item));
    return result;
}

Json strings_json(const base::Vec<base::String> &values) {
    Json result = make_array<Json>();
    for (const auto &value : values) json_push(result, value);
    return result;
}

base::Vec<i32> ints(const Json &array) {
    base::Vec<i32> result;
    for (const auto &item : array.get_array()) result.push_back(item.as<i32>());
    return result;
}

Json ids(const base::Vec<engrave::ElementId> &items) {
    return mapped(items, [](const auto &x) { return Json(to_std_sv(engrave::to_string(x))); });
}

Json mix(const engrave::AudioMix &m) { return {{"volume_db", m.volume_db}, {"balance", m.balance}, {"mute", m.mute}, {"solo", m.solo}}; }

const char *kind(engrave::ValueKind k) {
    switch (k) {
        case engrave::ValueKind::BOOL: return "bool";
        case engrave::ValueKind::INT: return "int";
        case engrave::ValueKind::REAL: return "real";
        case engrave::ValueKind::STRING: return "string";
        case engrave::ValueKind::POINT: return "point";
        case engrave::ValueKind::SIZE: return "size";
        case engrave::ValueKind::COLOR: return "color";
        case engrave::ValueKind::FRACTION: return "fraction";
        case engrave::ValueKind::ENUM: return "enum";
        case engrave::ValueKind::INT_LIST: return "int_list";
        case engrave::ValueKind::OPAQUE: return "opaque";
    }
    assert(false);
    std::unreachable();
}

const char *unit(engrave::Unit u) {
    switch (u) {
        case engrave::Unit::NONE: return "none";
        case engrave::Unit::SPATIUM: return "spatium";
        case engrave::Unit::ABSOLUTE: return "absolute";
        case engrave::Unit::MILLIMETRE: return "millimetre";
        case engrave::Unit::DEGREE: return "degree";
    }
    assert(false);
    std::unreachable();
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
    std::unreachable();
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
    if (!j.is_string()) return base::Unexpected(invalid_error("invalid canonical element id"));
    const auto s = json_sv(j);
    auto id = engrave::element_id_from_string(s);
    if (!id || engrave::to_string(*id) != s) return base::Unexpected(invalid_error("invalid canonical element id"));
    return *id;
}

Result<engrave::Fraction> fraction(const Json &j) {
    if (!j.is_string()) return base::Unexpected(invalid_error("expected an exact fraction string"));
    const auto s = json_sv(j);
    if (s == "0") return engrave::Fraction{0, 1};
    const auto slash = s.find('/');
    if (slash == s.npos) return base::Unexpected(invalid_error("expected numerator/denominator"));
    auto n = signed_decimal(s.substr(0, slash));
    if (!n) return base::Unexpected(base::move(n.error()));
    auto d = signed_decimal(s.substr(slash + 1));
    if (!d) return base::Unexpected(base::move(d.error()));
    if (*d <= 0) return base::Unexpected(invalid_error("fraction denominator must be positive"));
    return engrave::Fraction{*n, *d};
}

Result<engrave::ScoreSel> score(const Json &j) {
    if (!j.contains("excerpt")) return engrave::ScoreSel{base::nullopt};
    auto ex = eid(j.at("excerpt"));
    if (!ex) return base::Unexpected(base::move(ex.error()));
    return engrave::ScoreSel{*ex};
}

bool is_relative_position(const Json &j) { return j.is_object() && !j.contains("kind") && !j.contains("from_op"); }

Result<engrave::RelativePosition> relative_position(const Json &j) {
    if (!is_relative_position(j) || !j.contains("measure")) {
        return base::Unexpected(invalid_error("expected {measure, staff?, voice?, offset?}"));
    }
    engrave::Fraction offset{0, 1};
    if (j.contains("offset")) {
        auto parsed = fraction(j.at("offset"));
        if (!parsed) return base::Unexpected(base::move(parsed.error()));
        offset = *parsed;
    }
    // The wire ordinals are 1-based and validated positive; the engine counts from 0.
    return engrave::RelativePosition{
        {j.at("measure").as<i32>() - 1}, json_value<i32>(j, "staff", 1) - 1, json_value<i32>(j, "voice", 1) - 1, offset};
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
    const auto k = json_sv(j.at("kind"));
    if (k == "segment") {
        auto measure = eid(j.at("measure"));
        if (!measure) return base::Unexpected(base::move(measure.error()));
        auto tick = fraction(j.at("tick"));
        if (!tick) return base::Unexpected(base::move(tick.error()));
        return engrave::SegmentAddress{*measure, j.at("staff").as<i32>() - 1, j.at("voice").as<i32>() - 1, *tick,
                                       json_string(j.at("segment_kind"))};
    }
    if (k == "page") {
        auto sel = score(j);
        if (!sel) return base::Unexpected(base::move(sel.error()));
        return engrave::PageAddress{*sel, j.at("index").as<i32>()};
    }
    if (k == "system") {
        auto sel = score(j);
        if (!sel) return base::Unexpected(base::move(sel.error()));
        return engrave::SystemAddress{*sel, j.at("page").as<i32>(), j.at("index").as<i32>()};
    }
    if (k == "spanner_segment") {
        auto spanner = eid(j.at("spanner"));
        if (!spanner) return base::Unexpected(base::move(spanner.error()));
        return engrave::SpannerSegmentAddress{*spanner, j.at("index").as<i32>()};
    }
    return base::Unexpected(invalid_error("unknown address kind"));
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
        const auto op = j.at("from_op").as<usize>();
        if (op >= before) return base::Unexpected(invalid_error("OpRef must refer to an earlier operation"));
        return engrave::OpRef{op, j.at("item").as<usize>()};
    }
    return base::Unexpected(invalid_error("OpRef is only valid in an edit batch"));
}

Result<engrave::Value> value(const Json &j, engrave::ValueKind type, base::StrView path) {
    using namespace engrave;
    auto integral = [](const Json &n) { return n.holds<i64>() || (n.holds<u64>() && n.get<u64>() <= INT64_MAX); };
    auto shape = [&](std::initializer_list<const char *> keys) {
        return j.is_object() && j.size() == keys.size() &&
               base::all_of(keys.begin(), keys.end(), [&](const char *key) { return j.contains(key) && j.at(key).is_number(); });
    };
    if (j.is_null()) return Value{std::monostate{}};
    switch (type) {
        case ValueKind::BOOL:
            if (j.is_boolean()) return Value{j.get<bool>()};
            break;
        case ValueKind::INT:
            if (integral(j)) return Value{j.as<i64>()};
            break;
        case ValueKind::REAL:
            if (j.is_number()) return Value{j.as<f64>()};
            break;
        case ValueKind::STRING:
        case ValueKind::ENUM:
            if (j.is_string()) {
                const auto s = json_sv(j);
                if (!validate_xml_text(s)) break;
                return type == ValueKind::ENUM ? Value{Enum{base::String(s)}} : Value{base::String(s)};
            }
            break;
        case ValueKind::FRACTION:
            if (auto f = fraction(j)) return Value{*f};
            break;
        case ValueKind::POINT:
            if (shape({"x", "y"})) return Value{Point{j.at("x").as<f64>(), j.at("y").as<f64>()}};
            break;
        case ValueKind::SIZE:
            if (shape({"w", "h"})) return Value{Size{j.at("w").as<f64>(), j.at("h").as<f64>()}};
            break;
        case ValueKind::COLOR:
            if (shape({"r", "g", "b", "a"})) {
                const auto &obj = j.get_object();
                bool ok = true;
                for (const auto &[k, v] : obj) {
                    if (!integral(v) || v.as<i64>() < 0 || v.as<i64>() > 255) {
                        ok = false;
                        break;
                    }
                }
                if (ok) {
                    return Value{Color{j.at("r").as<u8>(), j.at("g").as<u8>(), j.at("b").as<u8>(), j.at("a").as<u8>()}};
                }
            }
            break;
        case ValueKind::INT_LIST:
            if (j.is_array()) {
                const auto &arr = j.get_array();
                if (base::all_of(arr.begin(), arr.end(), integral)) {
                    base::Vec<i64> ns;
                    ns.reserve(arr.size());
                    for (const auto &n : arr) ns.push_back(n.as<i64>());
                    return Value{base::move(ns)};
                }
            }
            break;
        case ValueKind::OPAQUE: break;
    }
    return base::Unexpected(invalid_error(base::format("{}: incompatible value; expected {}", path, kind(type))));
}

Result<base::String> path(const Json &j) {
    const auto s = json_sv(j);
    if (s.find('\0') != base::StrView::npos) return base::Unexpected(invalid_error("path contains a NUL byte"));
    if (!engrave::fs::is_valid_utf8(s)) return base::Unexpected(invalid_error("path is not valid UTF-8"));
    return base::String(s);
}

base::String path_text(base::StrView p) { return engrave::fs::to_generic(p); }

} // namespace detail

Result<u64> decode_revision(const Json &j) {
    if (!j.is_string()) return base::Unexpected(invalid_error("revision must be a decimal string"));
    const auto s = json_sv(j);
    u64 n{};
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
    if (ec != std::errc{} || end != s.data() + s.size() || base::format("{}", n) != s) {
        return base::Unexpected(invalid_error("revision is not a canonical uint64 decimal"));
    }
    return n;
}

Result<engrave::ScoreSel> decode_score(const Json &j) { return detail::score(j); }

Result<engrave::Ref> decode_ref(const Json &j) { return detail::ref(j, false, ~usize(0)); }

Result<engrave::Query> decode_query(const Json &j) {
    if (auto ok = detail::validate_tool("score_query", Json{{"document", "doc-A-1"}, {"mode", "elements"}, {"query", j}}); !ok) {
        return base::Unexpected(base::move(ok.error()));
    }
    engrave::Query q;
    if (j.contains("excerpt")) {
        auto sel = detail::score(j);
        if (!sel) return base::Unexpected(base::move(sel.error()));
        q.score = *sel;
    }
    if (j.contains("types")) q.types = strings(j.at("types"));
    if (j.contains("first_measure")) q.first_measure = j.at("first_measure").as<i32>() - 1;
    if (j.contains("measure_count")) q.measure_count = j.at("measure_count").as<i32>();
    if (j.contains("from_measure")) {
        auto id = detail::eid(j.at("from_measure"));
        if (!id) return base::Unexpected(base::move(id.error()));
        q.from_measure = *id;
    }
    if (j.contains("to_measure")) {
        auto id = detail::eid(j.at("to_measure"));
        if (!id) return base::Unexpected(base::move(id.error()));
        q.to_measure = *id;
    }
    if (j.contains("staves")) {
        q.staves = ints(j.at("staves"));
        for (auto &n : q.staves) --n;
    }
    if (j.contains("voices")) {
        q.voices = ints(j.at("voices"));
        for (auto &n : q.voices) --n;
    }
    if (j.contains("from_tick")) {
        auto tick = detail::fraction(j.at("from_tick"));
        if (!tick) return base::Unexpected(base::move(tick.error()));
        q.from_tick = *tick;
    }
    if (j.contains("to_tick")) {
        auto tick = detail::fraction(j.at("to_tick"));
        if (!tick) return base::Unexpected(base::move(tick.error()));
        q.to_tick = *tick;
    }
    if (j.contains("props")) q.props = strings(j.at("props"));
    if (j.contains("layout_boxes")) q.layout_boxes = j.at("layout_boxes").get<bool>();
    if (j.contains("limit")) q.limit = j.at("limit").as<usize>();
    if (j.contains("cursor")) q.cursor = j.at("cursor").as<usize>();
    return q;
}

Json encode(const engrave::Value &v) {
    return std::visit(
        [](const auto &x) -> Json {
            using T = base::decay_t<decltype(x)>;
            if constexpr (base::SameAs<T, std::monostate>) {
                return nullptr;
            } else if constexpr (base::SameAs<T, bool>) {
                return Json(x);
            } else if constexpr (base::SameAs<T, i64>) {
                return Json(x);
            } else if constexpr (base::SameAs<T, f64>) {
                return Json(x);
            } else if constexpr (base::SameAs<T, base::String>) {
                return Json(to_std_sv(x));
            } else if constexpr (base::SameAs<T, engrave::Fraction>) {
                return fraction_json(x);
            } else if constexpr (base::SameAs<T, engrave::Point>) {
                return {{"x", x.x}, {"y", x.y}};
            } else if constexpr (base::SameAs<T, engrave::Size>) {
                return {{"w", x.w}, {"h", x.h}};
            } else if constexpr (base::SameAs<T, engrave::Color>) {
                return {{"r", x.r}, {"g", x.g}, {"b", x.b}, {"a", x.a}};
            } else if constexpr (base::SameAs<T, engrave::Enum>) {
                return Json(to_std_sv(x.token));
            } else if constexpr (base::SameAs<T, base::Vec<i64>>) {
                return mapped(x, [](auto n) { return Json(n); });
            } else if constexpr (base::SameAs<T, engrave::Opaque>) {
                return {{"kind", "opaque"}, {"type", to_std_sv(x.type)}};
            }
        },
        v);
}

Json encode(const engrave::PropertyRead &p) {
    return {{"name", to_std_sv(p.name)}, {"value", encode(p.value)}, {"is_default", p.is_default}, {"styled", p.styled}};
}

Json encode(const engrave::Diagnostic &d) {
    return {{"severity", d.severity == engrave::Severity::INFO ? "info" : "warning"}, {"message", to_std_sv(d.message)}};
}

Json encode(const engrave::Outline &o) {
    auto parts = mapped(o.parts, [](const auto &p) {
        return Json{{"id", to_std_sv(engrave::to_string(p.id))},
                    {"name", to_std_sv(p.name)},
                    {"instrument_id", to_std_sv(p.instrument_id)},
                    {"staves", mapped(p.staves, [](const auto &s) {
                         return Json{{"id", to_std_sv(engrave::to_string(s.id))},
                                     {"staff", s.index + 1},
                                     {"part", s.part},
                                     {"group", to_std_sv(s.group)},
                                     {"lines", s.lines},
                                     {"invisible", s.invisible}};
                     })}};
    });
    auto measures = mapped(o.measures, [](const auto &m) {
        return Json{{"id", to_std_sv(engrave::to_string(m.id))},
                    {"measure", m.index + 1},
                    {"tick", fraction_json(m.tick)},
                    {"duration", fraction_json(m.duration)}};
    });
    auto sigs = mapped(o.signatures, [](const auto &s) {
        Json j{{"type", to_std_sv(s.type)},
               {"tick", fraction_json(s.tick)},
               {"staff", detail::one_based(s.staff)},
               {"timesig", s.timesig ? fraction_json(*s.timesig, true) : Json(nullptr)},
               {"key", s.key},
               {"bpm", s.bpm},
               {"text", to_std_sv(s.text)}};
        if (s.id) j["id"] = to_std_sv(engrave::to_string(*s.id));
        return j;
    });
    auto excerpts = mapped(o.excerpts, [](const auto &e) {
        return Json{
            {"id", to_std_sv(engrave::to_string(e.id))}, {"name", to_std_sv(e.name)}, {"pages", e.pages ? Json(*e.pages) : Json(nullptr)}};
    });
    return {{"title", to_std_sv(o.title)},
            {"subtitle", to_std_sv(o.subtitle)},
            {"composer", to_std_sv(o.composer)},
            {"poet", to_std_sv(o.poet)},
            {"timesig", to_std_sv(o.timesig)},
            {"mscore_version", to_std_sv(o.mscore_version)},
            {"file_version", o.file_version},
            {"pages", o.pages ? Json(*o.pages) : Json(nullptr)},
            {"measure_count", o.measure_count},
            {"key", o.key},
            {"duration", o.duration},
            {"parts", parts},
            {"measures", measures},
            {"signatures", sigs},
            {"excerpts", excerpts}};
}

Json encode(const engrave::QueryResult &q) {
    auto elements = mapped(q.elements, [](const auto &e) {
        Json box = nullptr;
        if (e.box) box = Json{{"page", e.box->page}, {"x", e.box->x}, {"y", e.box->y}, {"width", e.box->width}, {"height", e.box->height}};
        return Json{{"id", to_std_sv(engrave::to_string(e.id))},
                    {"type", to_std_sv(e.type)},
                    {"score", score_json(e.score)},
                    {"measure", eid_json(e.measure)},
                    {"measure_number", detail::one_based(e.measure_index)},
                    {"staff", detail::one_based(e.staff)},
                    {"voice", detail::one_based(e.voice)},
                    {"tick", fraction_json(e.tick)},
                    {"duration", fraction_json(e.duration)},
                    {"parent", eid_json(e.parent)},
                    {"links", ids(e.links)},
                    {"box", box},
                    {"props", mapped(e.props, [](const auto &p) { return encode(p); })}};
    });
    return {{"elements", elements}, {"total", q.total}, {"next_cursor", q.next_cursor ? Json(*q.next_cursor) : Json(nullptr)}};
}

Json encode(const engrave::EditResult &r) {
    return {
        {"revision", to_std_sv(base::format("{}", r.revision))},
        {"applied", r.applied},
        {"ops",
         mapped(r.ops, [](const auto &o) { return Json{{"created", mapped(o.created, [](const auto &id) { return eid_json(id); })}}; })},
        {"created", ids(r.created)},
        {"removed", ids(r.removed)},
        {"replaced", ids(r.replaced)},
        {"diagnostics", mapped(r.diagnostics, [](const auto &d) { return encode(d); })}};
}

Json encode(const engrave::AudioTracks &a) {
    return {{"tracks", mapped(a.tracks,
                              [](const auto &t) {
                                  return Json{{"track", t.track},
                                              {"part_id", to_std_sv(t.part_id)},
                                              {"instrument_id", to_std_sv(t.instrument_id)},
                                              {"part_name", to_std_sv(t.part_name)},
                                              {"instrument_name", to_std_sv(t.instrument_name)},
                                              {"chord_symbols", t.chord_symbols},
                                              {"mix", mix(t.mix)}};
                              })},
            {"master", mix(a.master)}};
}

Json encode(const engrave::TypeInfo &t) {
    return {{"type", to_std_sv(t.type)}, {"props", mapped(t.props, [](const auto &p) {
                                              return Json{{"name", to_std_sv(p.name)},  {"kind", kind(p.kind)},
                                                          {"unit", unit(p.unit)},       {"enum_tokens", strings_json(p.enum_tokens)},
                                                          {"settable", p.settable},     {"link", p.link},
                                                          {"group", to_std_sv(p.group)}};
                                          })}};
}

Json encode(const engrave::StyleInfo &s) {
    return {{"name", to_std_sv(s.name)},
            {"kind", kind(s.kind)},
            {"unit", unit(s.unit)},
            {"enum_tokens", strings_json(s.enum_tokens)},
            {"default_value", encode(s.default_value)}};
}

Json encode(const engrave::TemplateInfo &t) {
    return {{"id", to_std_sv(t.id)},
            {"title", to_std_sv(t.title)},
            {"category", to_std_sv(t.category)},
            {"path", to_std_sv(detail::path_text(t.path))}};
}

Json encode(const engrave::Capabilities &c) {
    auto format = [](engrave::Format f) -> const char * {
        switch (f) {
            case engrave::Format::MSCZ: return "mscz";
            case engrave::Format::MSCX: return "mscx";
            case engrave::Format::MUSIC_XML: return "musicxml";
            case engrave::Format::MXL: return "mxl";
            case engrave::Format::MIDI: return "midi";
            case engrave::Format::GUITAR_PRO: return "guitarpro";
            case engrave::Format::MNX: return "mnx";
        }
        assert(false);
        std::unreachable();
    };
    auto render = [](engrave::RenderFormat f) -> const char * {
        switch (f) {
            case engrave::RenderFormat::PDF: return "pdf";
            case engrave::RenderFormat::PNG: return "png";
            case engrave::RenderFormat::SVG: return "svg";
        }
        assert(false);
        std::unreachable();
    };
    auto audio = [](engrave::AudioFormat f) -> const char * {
        switch (f) {
            case engrave::AudioFormat::WAV: return "wav";
            case engrave::AudioFormat::FLAC: return "flac";
            case engrave::AudioFormat::OPUS: return "opus";
            case engrave::AudioFormat::MP3: return "mp3";
        }
        assert(false);
        std::unreachable();
    };
    return {{"engine_version", to_std_sv(c.engine_version)},
            {"import_formats", mapped(c.import_formats, [&](auto f) { return Json(format(f)); })},
            {"export_formats", mapped(c.export_formats, [&](auto f) { return Json(format(f)); })},
            {"render_formats", mapped(c.render_formats, [&](auto f) { return Json(render(f)); })},
            {"audio_formats", mapped(c.audio_formats, [&](auto f) { return Json(audio(f)); })},
            {"soundfonts", mapped(c.soundfonts, [](const auto &p) { return Json(to_std_sv(detail::path_text(p))); })},
            {"audio_sample_rate", c.audio_sample_rate}};
}

Json encode(const base::Vec<engrave::ExportWarning> &warnings) {
    Json result = make_array<Json>();
    for (const auto &warning : warnings) {
        Json item = {{"code", to_std_sv(warning.code)}, {"message", to_std_sv(warning.message)}};
        if (warning.object) item["object"] = Json{{"kind", to_std_sv(warning.object->kind)}, {"id", to_std_sv(warning.object->id)}};
        json_push(result, base::move(item));
    }
    return result;
}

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
    Json err = {{"code", to_std_sv(e.code)}, {"message", to_std_sv(e.message)}};
    if (e.op_index) err["op_index"] = *e.op_index;
    if (e.applied) err["applied"] = static_cast<u64>(*e.applied);
    if (e.poisoned) err["poisoned"] = *e.poisoned;
    if (e.document) err["document"] = to_std_sv(*e.document);
    if (e.current_revision) err["current_revision"] = to_std_sv(base::format("{}", *e.current_revision));
    if (e.revision) err["revision"] = to_std_sv(base::format("{}", *e.revision));
    if (e.created) err["created"] = ids(*e.created);
    if (e.removed) err["removed"] = ids(*e.removed);
    if (e.replaced) err["replaced"] = ids(*e.replaced);
    if (!e.diagnostics.empty()) err["diagnostics"] = mapped(e.diagnostics, [](const auto &d) { return encode(d); });
    if (!e.published_artifacts.empty()) err["published_artifacts"] = strings_json(e.published_artifacts);
    if (!e.export_warnings.empty()) err["export_warnings"] = encode(e.export_warnings);
    return {{"ok", false}, {"error", err}};
}

} // namespace music::api
