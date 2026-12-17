module engrave_mcp.host;

import engrave;
import engrave_mcp.decode_internal;
import engrave_mcp.json;
import engrave_mcp.types;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.reflect;
import loia.sys;
import loia.text;

namespace music::api::json_wire {

struct StaffWire {
    engrave::ElementId id{};
    i32 staff = 0;
    i32 part = 0;
    loia::String group{};
    i32 lines = 0;
    bool invisible = false;
};

struct PartWire {
    engrave::ElementId id{};
    i32 part = 0;
    loia::String name{};
    loia::String instrument_id{};
    loia::Vec<StaffWire> staves{};
};

struct MeasureWire {
    loia::Optional<engrave::ElementId> id{};
    i32 measure = 0;
    i32 printed_measure = 0;
    bool pickup = false;
    engrave::Fraction tick{};
    engrave::Fraction duration{};
};

struct SignatureWire {
    loia::String type{};
    engrave::Fraction tick{};
    loia::Optional<i32> measure{};
    loia::Optional<engrave::Fraction> offset{};
    loia::Optional<i64> staff{};
    loia::Optional<loia::String> timesig{};
    i32 key = 0;
    loia::Optional<i32> written_key{};
    double bpm = 0;
    loia::String text{};
    loia::Optional<engrave::ElementId> id{};
};

struct ExcerptWire {
    engrave::ElementId id{};
    loia::String name{};
    loia::Optional<i32> pages{};
};

struct OutlineWire {
    loia::String title{};
    loia::String subtitle{};
    loia::String composer{};
    loia::String poet{};
    loia::String timesig{};
    loia::String mscore_version{};
    i32 file_version = 0;
    loia::Optional<i32> pages{};
    i32 measure_count = 0;
    i32 key = 0;
    double duration = 0;
    loia::Vec<PartWire> parts{};
    loia::Vec<MeasureWire> measures{};
    loia::Vec<SignatureWire> signatures{};
    loia::Vec<ExcerptWire> excerpts{};
};

struct LayoutBoxWire {
    i64 page = 0;
    double x = 0;
    double y = 0;
    double width = 0;
    double height = 0;
};

struct ElementInfoWire {
    engrave::ElementId id{};
    loia::String type{};
    engrave::ScoreSel score{};
    loia::Optional<engrave::ElementId> measure{};
    loia::Optional<i32> bar{};
    loia::Optional<i64> measure_number{};
    loia::Optional<i64> staff{};
    loia::Optional<i64> voice{};
    engrave::Fraction tick{};
    loia::Optional<engrave::Fraction> offset{};
    engrave::Fraction duration{};
    loia::Optional<engrave::ElementId> parent{};
    loia::Vec<engrave::ElementId> links{};
    loia::Optional<LayoutBoxWire> box{};
    loia::Vec<engrave::PropertyRead> props{};
    bool visible = true;
};

struct QueryResultWire {
    loia::Vec<ElementInfoWire> elements{};
    usize total = 0;
    loia::Optional<usize> next_cursor{};
};

struct TemplateInfoWire {
    loia::String id{};
    loia::String title{};
    loia::String category{};
    loia::String path{};
};

struct CapabilitiesWire {
    loia::String engine_version{};
    loia::Vec<engrave::Format> import_formats{};
    loia::Vec<engrave::Format> export_formats{};
    loia::Vec<engrave::RenderFormat> render_formats{};
    loia::Vec<engrave::AudioFormat> audio_formats{};
    loia::Vec<loia::String> soundfonts{};
    i32 audio_sample_rate = 0;
};

struct ErrorBodyWire {
    HostErrorCode code{};
    loia::String message{};
    loia::Optional<usize> op_index{};
    loia::Optional<u64> applied{};
    loia::Optional<bool> poisoned{};
    loia::Optional<loia::String> document{};
    loia::Optional<loia::String> current_revision{};
    loia::Optional<loia::String> revision{};
    loia::Optional<loia::Vec<engrave::ElementId>> created{};
    loia::Optional<loia::Vec<engrave::ElementId>> removed{};
    loia::Optional<loia::Vec<engrave::ElementId>> replaced{};
    loia::Optional<loia::Vec<engrave::Diagnostic>> diagnostics{};
    loia::Optional<loia::Vec<loia::String>> published_artifacts{};
    loia::Optional<loia::Vec<engrave::ExportWarning>> export_warnings{};
};

} // namespace music::api::json_wire

namespace loia {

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
    static constexpr auto fields = json_fields(json_field(&T::measure, json_emit_null), json_field(&T::offset, json_emit_null),
                                               json_field(&T::staff, json_emit_null), json_field(&T::timesig, json_emit_null));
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
struct JsonMeta<music::api::json_wire::LayoutBoxWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<music::api::json_wire::ElementInfoWire> {
    using T = music::api::json_wire::ElementInfoWire;
    static constexpr auto order = JsonFieldOrder::Sorted;
    static constexpr auto fields =
        json_fields(json_field(&T::measure, json_emit_null), json_field(&T::measure_number, json_emit_null),
                    json_field(&T::staff, json_emit_null), json_field(&T::voice, json_emit_null), json_field(&T::offset, json_emit_null),
                    json_field(&T::parent, json_emit_null), json_field(&T::box, json_emit_null));
};

template <>
struct JsonMeta<music::api::json_wire::QueryResultWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
    static constexpr bool emit_null_optionals = true;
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

} // namespace loia

namespace music::api {

static_assert(query_max_results == engrave::max_query_results);

namespace detail {

engrave::SegmentAddress segment_from_wire(SegmentAddressWire &&w) {
    return engrave::SegmentAddress{w.measure, w.staff - 1, w.voice - 1, w.tick, loia::move(w.segment_kind)};
}

engrave::Address address_from_wire(AddressWire &&wire) {
    return loia::visit(
        [](auto &&w) -> engrave::Address {
            using T = loia::decay_t<decltype(w)>;
            if constexpr (loia::SameAs<T, SegmentAddressWire>) {
                return segment_from_wire(loia::move(w));
            } else if constexpr (loia::SameAs<T, PageAddressWire>) {
                return engrave::PageAddress{engrave::ScoreSel{w.excerpt}, w.index - 1};
            } else if constexpr (loia::SameAs<T, SystemAddressWire>) {
                return engrave::SystemAddress{engrave::ScoreSel{w.excerpt}, w.page - 1, w.index - 1};
            } else {
                return engrave::SpannerSegmentAddress{w.spanner, w.index - 1};
            }
        },
        loia::move(wire));
}

engrave::AuthoredTargetRef authored_from_wire(AuthoredTargetWire &&w) {
    return engrave::AuthoredTargetRef{w.owner, loia::move(w.role), w.ordinal.value_or(1) - 1, w.subordinal.value_or(1) - 1};
}

loia::Expected<engrave::Pitch, TokenError> pitch_from_wire(const PitchWire &wire) {
    if (const auto *midi = loia::get_if<i32>(&wire)) {
        if (*midi < 0 || *midi > 127) {
            return loia::Unexpected(TokenError{"invalid pitch", "a MIDI number from 0 to 127 or a spelled pitch such as Eb4"});
        }
        return engrave::Pitch{*midi};
    }
    const auto token = loia::get<loia::String>(wire).view();
    if (token.starts_with('d')) {
        const auto key = engrave::parse_drum_key(token);
        if (!key) return loia::Unexpected(key.error());
        return engrave::Pitch{key->key};
    }
    auto spelled = engrave::parse_spelled_pitch(token);
    if (!spelled) return loia::Unexpected(spelled.error());
    return engrave::Pitch{.spelled = *spelled};
}

loia::Expected<engrave::Ref, TokenError> selector_from_wire(ElementAtWire &&w) {
    const auto make_measure = [&]() -> engrave::MeasureIndex {
        return w.bar ? engrave::MeasureIndex{*w.bar, true} : engrave::MeasureIndex{*w.measure - 1, false};
    };
    if (w.part) return engrave::Ref{engrave::PartIndex{*w.part - 1}};
    if (w.has_type("staff")) return engrave::Ref{engrave::StaffIndex{*w.staff - 1}};
    if (w.has_type("measure")) return engrave::Ref{make_measure()};
    engrave::ElementAt at{
        .at = {make_measure(), w.staff.value_or(1) - 1, w.voice.value_or(1) - 1, w.offset.value_or(engrave::Fraction{0, 1})},
        .staff_explicit = w.staff.has_value(),
        .offset_explicit = w.offset.has_value(),
        .voice_explicit = w.voice.has_value(),
    };
    if (w.note) at.note_index = *w.note - 1;
    if (w.pitch) {
        auto pitch = pitch_from_wire(*w.pitch);
        if (!pitch) return loia::Unexpected(pitch.error());
        at.pitch = loia::move(*pitch);
    }
    at.type = loia::move(w.type);
    if (w.index) at.index = *w.index - 1;
    return engrave::Ref{loia::move(at)};
}

engrave::Query query_from_wire(QueryFilterWire &&w) {
    engrave::Query q;
    if (w.types) {
        for (auto &t : *w.types) q.types.push_back(loia::move(t.value));
    }
    if (w.measure.has_value()) q.first_measure = w.measure.value() - 1;
    if (w.count.has_value()) q.measure_count = w.count.value();
    if (w.staves) {
        for (const auto &s : *w.staves) q.staves.push_back(s.value - 1);
    }
    if (w.voices) {
        for (const auto &v : *w.voices) q.voices.push_back(v.value - 1);
    }
    q.from_offset = w.from_offset;
    q.to_offset = w.to_offset;
    if (w.props) {
        for (auto &p : *w.props) q.props.push_back(loia::move(p.value));
    }
    if (w.limit.has_value()) q.limit = w.limit.value();
    if (w.cursor.has_value()) q.cursor = w.cursor.value();
    return q;
}

Result<engrave::Value> value(loia::JsonRef j, engrave::ValueKind type, loia::StrView path) {
    using namespace engrave;
    if (j.is_null()) return Value{loia::Monostate{}};
    switch (type) {
        case ValueKind::BOOL:
            if (const auto b = j.try_bool(); b.has_value()) return Value{*b};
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
                return type == ValueKind::ENUM ? Value{Enum{loia::String(*s)}} : Value{loia::String(*s)};
            }
            break;
        case ValueKind::FRACTION:
            if (const auto f = loia::from_json_dom<Fraction>(j)) return Value{*f};
            break;
        case ValueKind::POINT:
            if (auto p = loia::from_json_dom<Point>(j)) return Value{*p};
            break;
        case ValueKind::SIZE:
            if (auto sz = loia::from_json_dom<Size>(j)) return Value{*sz};
            break;
        case ValueKind::COLOR:
            if (auto c = loia::from_json_dom<Color>(j)) return Value{*c};
            break;
        case ValueKind::INT_LIST:
            if (j.is_array()) {
                const auto elems = j.elements();
                loia::Vec<i64> ns;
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
                if (ok) return Value{loia::move(ns)};
            }
            break;
        case ValueKind::OPAQUE: break;
    }
    return loia::Unexpected(invalid_error(loia::format("{}: incompatible value; expected {}", path, json_enum_name(type))));
}

loia::String path_text(loia::StrView p) { return loia::path::to_generic(p); }

} // namespace detail

Result<u64> decode_revision(const Json &j) {
    if (const auto n = j.try_int<u64>()) return *n;
    const auto s = j.try_str();
    if (!s) return loia::Unexpected(detail::invalid_error("revision must be an unsigned integer or decimal string"));
    const auto n = detail::canonical_decimal<u64>(*s);
    if (!n) return loia::Unexpected(detail::invalid_error("revision is not a canonical uint64 decimal"));
    return *n;
}

Result<engrave::Ref> decode_ref(const Json &j) {
    auto wire = detail::decode_as<detail::QueryTargetWire>(j);
    if (!wire) return loia::Unexpected(loia::move(wire.error()));
    return loia::move(wire->ref);
}

Json encode(const engrave::Value &v) {
    return loia::visit(
        [](const auto &x) -> Json {
            using T = loia::decay_t<decltype(x)>;
            if constexpr (loia::SameAs<T, loia::Monostate>) {
                return nullptr;
            } else if constexpr (loia::SameAs<T, engrave::Enum>) {
                return Json(x.token);
            } else {
                return loia::to_json_dom(x);
            }
        },
        v);
}

namespace {
engrave::PropertyRead format_property_read(const engrave::PropertyRead &p) {
    if (p.name == "syllabic") {
        if (const auto *n = loia::get_if<i64>(&p.value)) {
            loia::StrView token;
            switch (*n) {
                case 0: token = "single"; break;
                case 1: token = "begin"; break;
                case 2: token = "end"; break;
                case 3: token = "middle"; break;
                default: break;
            }
            if (!token.empty()) {
                engrave::PropertyRead copy = p;
                copy.value = engrave::Value{loia::String(token)};
                return copy;
            }
        }
    }
    return p;
}
} // namespace

Json encode(const engrave::PropertyRead &p) { return loia::to_json_dom(format_property_read(p)); }

Json encode(const engrave::StyleRead &s) { return loia::to_json_dom(s); }

Json encode(const engrave::Diagnostic &d) { return loia::to_json_dom(d); }

Json encode(const engrave::Outline &o, bool include_ids) {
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
    // Parts, staves and bars are numbered from 1, as score_edit takes them.
    wire.parts.reserve(o.parts.size());
    for (const auto &p : o.parts) {
        json_wire::PartWire pw{
            .id = p.id, .part = static_cast<i32>(wire.parts.size()) + 1, .name = p.name, .instrument_id = p.instrument_id};
        pw.staves.reserve(p.staves.size());
        for (const auto &s : p.staves) {
            pw.staves.push_back({s.id, s.index + 1, s.part + 1, s.group, s.lines, s.invisible});
        }
        wire.parts.push_back(loia::move(pw));
    }
    wire.measures.reserve(o.measures.size());
    for (const auto &m : o.measures) {
        wire.measures.push_back({include_ids ? loia::Optional<engrave::ElementId>(m.id) : loia::nullopt, m.index + 1, m.printed_measure,
                                 m.pickup, m.tick, m.duration});
    }
    // Signatures and measures are both in score order, so one pass finds the bar holding each signature. A
    // signature at the very end of the score belongs to the last bar.
    wire.signatures.reserve(o.signatures.size());
    usize bar = 0;
    for (const auto &s : o.signatures) {
        while (bar + 1 < o.measures.size() && o.measures[bar + 1].tick <= s.tick) ++bar;
        loia::Optional<i32> measure;
        loia::Optional<engrave::Fraction> offset;
        if (bar < o.measures.size() && o.measures[bar].tick <= s.tick) {
            const auto &start = o.measures[bar].tick;
            measure = o.measures[bar].index + 1;
            offset = engrave::Fraction{s.tick.num * start.den - start.num * s.tick.den, s.tick.den * start.den};
        }
        wire.signatures.push_back({
            .type = s.type,
            .tick = s.tick,
            .measure = measure,
            .offset = offset,
            .staff = detail::one_based_opt(s.staff),
            .timesig = s.timesig ? loia::Optional(detail::format_fraction(*s.timesig, false)) : loia::nullopt,
            .key = s.key,
            .written_key = s.written_key,
            .bpm = s.bpm,
            .text = s.text,
            .id = s.id,
        });
    }
    wire.excerpts.reserve(o.excerpts.size());
    for (const auto &e : o.excerpts) {
        wire.excerpts.push_back({e.id, e.name, e.pages});
    }
    return loia::to_json_dom(wire);
}

Json encode(const engrave::QueryResult &q) {
    json_wire::QueryResultWire wire{.total = q.total, .next_cursor = q.next_cursor};
    wire.elements.reserve(q.elements.size());
    for (const auto &e : q.elements) {
        loia::Optional<json_wire::LayoutBoxWire> box;
        if (const auto &b = e.box) box = json_wire::LayoutBoxWire{static_cast<i64>(b->page) + 1, b->x, b->y, b->width, b->height};
        loia::Vec<engrave::PropertyRead> props;
        props.reserve(e.props.size());
        for (const auto &p : e.props) props.push_back(format_property_read(p));
        wire.elements.push_back({
            .id = e.id,
            .type = e.type,
            .score = e.score,
            .measure = e.measure,
            .bar = e.printed_measure >= 0 ? loia::Optional<i32>(e.printed_measure) : loia::nullopt,
            .measure_number = detail::one_based_opt(e.measure_index),
            .staff = detail::one_based_opt(e.staff),
            .voice = detail::one_based_opt(e.voice),
            .tick = e.tick,
            .offset = e.offset,
            .duration = e.duration,
            .parent = e.parent,
            .links = e.links,
            .box = box,
            .props = loia::move(props),
            .visible = e.visible,
        });
    }
    return loia::to_json_dom(wire);
}

Json encode(const engrave::Position &p) {
    Json out = json_obj({{"measure", detail::one_based(p.measure_index)},
                         {"offset", detail::format_fraction(p.offset)},
                         {"staff", detail::one_based(p.staff)},
                         {"voice", detail::one_based(p.voice)},
                         {"measure_id", p.measure == engrave::ElementId{} ? Json(nullptr) : Json(engrave::to_string(p.measure))}});
    if (p.printed_measure >= 0) json_set(out, "bar", p.printed_measure);
    return out;
}

Json encode(const engrave::LintFinding &f) {
    Json out = json_obj({{"rule", json_enum_name(f.rule)},
                         {"severity", json_enum_name(f.severity)},
                         {"at", encode(f.at)},
                         {"elements", loia::to_json_dom(f.elements)},
                         {"message", f.message}});
    if (f.end) json_set(out, "end", encode(*f.end));
    if (f.gap_sp) json_set(out, "gap_sp", *f.gap_sp);
    if (f.threshold_sp) json_set(out, "threshold_sp", *f.threshold_sp);
    if (f.page && *f.page >= 0) json_set(out, "page", static_cast<i64>(*f.page) + 1);
    if (f.system && *f.system >= 0) json_set(out, "system", static_cast<i64>(*f.system) + 1);
    return out;
}

Json encode(const engrave::LayoutDrift &d) {
    Json items = make_array();
    for (const auto &item : d.items) {
        Json j = json_obj({{"kind", json_enum_name(item.kind)}, {"at", encode(item.at)}, {"detail", item.detail}});
        if (item.end) json_set(j, "end", encode(*item.end));
        if (item.element) json_set(j, "element", engrave::to_string(*item.element));
        json_push(items, loia::move(j));
    }
    return json_obj({{"baseline_revision", loia::format("{}", d.baseline_revision)},
                     {"current_revision", loia::format("{}", d.current_revision)},
                     {"items", loia::move(items)}});
}

Json encode(const engrave::EditResult &r, bool ids) {
    Json out = json_obj({{"revision", loia::format("{}", r.revision)},
                         {"applied", r.applied},
                         {"created_count", r.created.size()},
                         {"removed_count", r.removed.size()},
                         {"replaced_count", r.replaced.size()},
                         {"diagnostics", loia::to_json_dom(r.diagnostics)}});
    if (ids) {
        Json ops = make_array();
        for (const auto &o : r.ops) json_push(ops, json_obj({{"created", loia::to_json_dom(o.created)}}));
        json_set(out, "created", loia::to_json_dom(r.created));
        json_set(out, "removed", loia::to_json_dom(r.removed));
        json_set(out, "replaced", loia::to_json_dom(r.replaced));
        json_set(out, "ops", loia::move(ops));
    }
    if (!r.findings.empty()) {
        Json findings = make_array();
        for (const auto &f : r.findings) json_push(findings, encode(f));
        json_set(out, "findings", loia::move(findings));
    }
    if (!r.dropped_overrides.empty()) {
        Json dropped = make_array();
        for (const auto &d : r.dropped_overrides) {
            json_push(dropped, json_obj({{"owner", engrave::to_string(d.owner)},
                                         {"role", d.role},
                                         {"ordinal", static_cast<i64>(d.ordinal) + 1},
                                         {"direction", d.direction},
                                         {"subordinal", static_cast<i64>(d.subordinal) + 1},
                                         {"property", d.property}}));
        }
        json_set(out, "dropped_overrides", loia::move(dropped));
    }
    return out;
}

namespace {

Json mix_json(double volume_db, double balance, bool mute, bool solo) {
    return json_obj({{"volume_db", volume_db}, {"balance", balance}, {"mute", mute}, {"solo", solo}});
}

// A track as score_export and set_mix select it: its 1-based part number, the part's EID and its instrument.
Json track_json(const engrave::TrackRef &ref, i32 part) {
    return json_obj({{"part", detail::one_based(part)},
                     {"part_eid", engrave::to_string(ref.part)},
                     {"instrument_id", ref.instrument_id},
                     {"chord_symbols", ref.chord_symbols}});
}

} // namespace

Json encode(engrave::AudioTracks tracks) {
    Json list = make_array();
    for (const auto &t : tracks.tracks) {
        Json j = track_json(t.ref, t.part);
        json_set(j, "part_name", t.part_name);
        json_set(j, "instrument_name", t.instrument_name);
        json_set(j, "mix", mix_json(t.mix.volume_db, t.mix.balance, t.mix.mute, t.mix.solo));
        if (t.soundfont) json_set(j, "soundfont", *t.soundfont);
        if (t.bank) json_set(j, "bank", *t.bank);
        if (t.program) json_set(j, "program", *t.program);
        json_push(list, loia::move(j));
    }
    const auto &m = tracks.master;
    return json_obj({{"tracks", loia::move(list)}, {"master", mix_json(m.volume_db, m.balance, m.mute, m.solo)}});
}

Json encode(const engrave::DocumentMix &mix, const engrave::AudioTracks &tracks) {
    Json list = make_array();
    for (const auto &t : mix.tracks) {
        const auto info = loia::find_if(tracks.tracks.begin(), tracks.tracks.end(), [&](const auto &i) { return i.ref == t.track; });
        Json j = track_json(t.track, info == tracks.tracks.end() ? -1 : info->part);
        json_merge(j, mix_json(t.gain_db, t.pan, t.mute, t.solo));
        const auto &resolved_sf = (info != tracks.tracks.end() && info->soundfont) ? info->soundfont : t.soundfont;
        const auto &resolved_bank = t.bank ? t.bank : (info != tracks.tracks.end() ? info->bank : loia::Optional<i32>{});
        const auto &resolved_program = t.program ? t.program : (info != tracks.tracks.end() ? info->program : loia::Optional<i32>{});
        if (resolved_sf) json_set(j, "soundfont", *resolved_sf);
        if (resolved_bank) json_set(j, "bank", *resolved_bank);
        if (resolved_program) json_set(j, "program", *resolved_program);
        json_push(list, loia::move(j));
    }
    const auto &m = mix.master;
    return json_obj({{"master", mix_json(m.volume_db, m.balance, m.mute, m.solo)},
                     {"tracks", loia::move(list)},
                     {"reverb", mix.reverb},
                     {"reverb_send", mix.reverb_send}});
}

Json encode(const engrave::TypeInfo &t) {
    bool needs_enrich = false;
    for (const auto &p : t.props) {
        if (p.name == "syllabic" || p.name == "no") {
            needs_enrich = true;
            break;
        }
    }
    if (!needs_enrich) return loia::to_json_dom(t);
    engrave::TypeInfo copy = t;
    loia::Optional<engrave::PropInfo> verse_alias;
    bool has_verse = false;
    for (auto &p : copy.props) {
        if (p.name == "syllabic" && p.enum_tokens.empty()) {
            p.enum_tokens = loia::Vec<loia::String>::of("single", "begin", "end", "middle");
        } else if (p.name == "no") {
            verse_alias = p;
            verse_alias->name = "verse";
        } else if (p.name == "verse") {
            has_verse = true;
        }
    }
    if (verse_alias && !has_verse) {
        copy.props.push_back(loia::move(*verse_alias));
        loia::sort(copy.props.begin(), copy.props.end(),
                   [](const engrave::PropInfo &a, const engrave::PropInfo &b) noexcept { return a.name < b.name; });
    }
    return loia::to_json_dom(copy);
}

Json encode(const engrave::StyleInfo &s) { return loia::to_json_dom(s); }

Json encode(const engrave::TemplateInfo &t) {
    return loia::to_json_dom(json_wire::TemplateInfoWire{t.id, t.title, t.category, detail::path_text(t.path)});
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
    return loia::to_json_dom(wire);
}

Json encode(const loia::Vec<engrave::ExportWarning> &warnings) { return loia::to_json_dom(warnings); }

namespace {

HostErrorCode host_code(engrave::ErrorCode code) noexcept {
    using enum engrave::ErrorCode;
    switch (code) {
        case INVALID_ARGUMENT: return HostErrorCode::INVALID_ARGUMENT;
        case INVALID_INPUT: return HostErrorCode::INVALID_INPUT;
        case UNSUPPORTED_FORMAT: return HostErrorCode::UNSUPPORTED_FORMAT;
        case NOT_FOUND: return HostErrorCode::NOT_FOUND;
        case STALE_HANDLE: return HostErrorCode::STALE_HANDLE;
        case RESOURCE_LIMIT: return HostErrorCode::RESOURCE_LIMIT;
        case UNSUPPORTED: return HostErrorCode::UNSUPPORTED;
        case IO: return HostErrorCode::IO;
        case REVISION_CONFLICT: return HostErrorCode::REVISION_CONFLICT;
        case EDIT_REJECTED: return HostErrorCode::EDIT_REJECTED;
        case POISONED: return HostErrorCode::POISONED;
        case CANCELLED: return HostErrorCode::CANCELLED;
        case ENGINE_FAILURE: return HostErrorCode::ENGINE_FAILURE;
    }
    return HostErrorCode::ENGINE_FAILURE;
}

} // namespace

HostError api_error(const engrave::Error &e) {
    loia::String message = e.message;
    auto field = e.field;
    if (!field && e.position && !e.position->field.empty()) field = e.position->field;
    using Kind = engrave::IndexRange::Kind;
    auto range = e.range;
    if (!range && e.position) {
        const auto &p = *e.position;
        range = engrave::IndexRange{static_cast<Kind>(p.kind), p.index, p.count};
    }
    if (range) {
        loia::StrView lane_prefix;
        if (e.message.starts_with("lane ")) {
            if (const auto colon = e.message.find(": ")) lane_prefix = e.message.view().substr(0, *colon + 2);
        }
        const auto index = static_cast<i64>(range->index) + 1;
        switch (range->kind) {
            case Kind::MEASURE:
            case Kind::STAFF:
            case Kind::VOICE: {
                const loia::StrView noun = range->kind == Kind::MEASURE ? "measure" : range->kind == Kind::STAFF ? "staff" : "voice";
                message = loia::format("{}{}: the score has no {} {} ({} available)", lane_prefix, field ? field->view() : noun, noun,
                                       index, range->count);
                break;
            }
            case Kind::PAGE:
                message = loia::format("{}page {} is outside the score ({} available)", lane_prefix, index, range->count);
                break;
            case Kind::NOTE: message = loia::format("{}note (1-based) must be in 1..{}", lane_prefix, range->count); break;
            case Kind::ELEMENT:
                message = loia::format("{}no matching element at index {} (1-based, {} available)", lane_prefix, index, range->count);
                break;
        }
    } else if (e.reason == engrave::Reason::NOTE_SELECTOR_REQUIRED) {
        message += ". Use note (1-based), for example note: 1";
    }
    if (e.poisoned && e.code != engrave::ErrorCode::POISONED) {
        if (!message.empty()) message += "; ";
        message += "document is poisoned: score_checkpoint restore or reopen the file";
    }
    HostError result{.code = host_code(e.code), .message = loia::move(message), .op_index = e.op_index};
    result.export_warnings = e.export_warnings;
    if (e.poisoned) result.poisoned = true;
    result.reason = e.reason;
    result.field = loia::move(field);
    result.at = e.at;
    result.range = range;
    result.lock_conflicts = e.lock_conflicts;
    return result;
}

Json error_envelope(const HostError &e) {
    json_wire::ErrorBodyWire body{
        .code = e.code,
        .message = e.message,
        .op_index = e.op_index,
        .applied = e.applied ? loia::Optional(static_cast<u64>(*e.applied)) : loia::nullopt,
        .poisoned = e.poisoned,
        .document = e.document,
        .current_revision = e.current_revision ? loia::Optional(loia::format("{}", *e.current_revision)) : loia::nullopt,
        .revision = e.revision ? loia::Optional(loia::format("{}", *e.revision)) : loia::nullopt,
        .created = e.created,
        .removed = e.removed,
        .replaced = e.replaced,
    };
    if (!e.diagnostics.empty()) body.diagnostics = e.diagnostics;
    if (!e.published_artifacts.empty()) body.published_artifacts = e.published_artifacts;
    if (!e.export_warnings.empty()) body.export_warnings = e.export_warnings;
    Json error = loia::to_json_dom(body);
    if (e.counts) {
        json_set(error, "created_count", e.counts->created);
        json_set(error, "removed_count", e.counts->removed);
        json_set(error, "replaced_count", e.counts->replaced);
    }
    if (e.reason != engrave::Reason::NONE) json_set(error, "reason", json_enum_name(e.reason));
    if (e.field) json_set(error, "field", *e.field);
    if (e.at) json_set(error, "at", encode(*e.at));
    if (e.range) {
        json_set(
            error, "range",
            json_obj(
                {{"kind", json_enum_name(e.range->kind)}, {"index", static_cast<i64>(e.range->index) + 1}, {"count", e.range->count}}));
    }
    if (!e.lock_conflicts.empty()) {
        Json conflicts = make_array();
        for (const auto &c : e.lock_conflicts) {
            json_push(conflicts, json_obj({{"kind", json_enum_name(c.kind)}, {"at", encode(c.at)}, {"detail", c.detail}}));
        }
        json_set(error, "lock_conflicts", loia::move(conflicts));
    }
    return json_obj({{"ok", false}, {"error", loia::move(error)}});
}

} // namespace music::api
