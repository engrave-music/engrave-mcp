module engrave_mcp.host;

import engrave;
import engrave_mcp.json;
import engrave_mcp.types;
import loia.containers.hash;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.text;

namespace music::api {
namespace {
using namespace engrave;

using detail::format_fraction;

struct ElementIdHash {
    using is_avalanching = void;

    u64 operator()(const ElementId &id) const noexcept { return loia::hash_combine(loia::Hash<u64>{}(id.hi), loia::Hash<u64>{}(id.lo)); }
};

// The engine numbers an endpoint's bar in the selected score even outside the window; -1 means that score lacks the bar.
Json position(const Position &p, bool ids) {
    loia::JsonObject j = loia::JsonObject::sorted();
    if (p.printed_measure >= 0) j.set("bar", p.printed_measure);
    j.set("measure", detail::one_based(p.measure_index));
    j.set("offset", format_fraction(p.offset));
    j.set("staff", detail::one_based(p.staff));
    j.set("voice", detail::one_based(p.voice));
    if (ids) j.set("measure_id", to_string(p.measure));
    return Json(loia::move(j));
}

Json notes(const loia::Vec<NoteMusic> &notes, bool ids, ReadPitchMode pitch_mode) {
    loia::JsonArray result;
    result.reserve(notes.size());
    for (const auto &note : notes) {
        loia::JsonObject j = loia::JsonObject::sorted();
        j.reserve(ids ? 5 : 3);
        if (auto *pitch = loia::get_if<PitchedNote>(&note.pitch)) {
            if (pitch_mode != ReadPitchMode::WRITTEN) {
                j.set("concert", format_spelled_pitch(pitch->concert));
                j.set("midi", pitch->midi);
            }
            if (pitch_mode != ReadPitchMode::CONCERT) {
                j.set("written", format_spelled_pitch(pitch->written));
            }
        } else {
            const auto &drum = loia::get<DrumNote>(note.pitch);
            j.set("drum", drum.key);
            if (drum.kit_name) j.set("kit_name", *drum.kit_name);
        }
        if (note.attrs.ghost) j.set("ghost", true);
        if (note.attrs.dead) j.set("dead", true);
        if (note.attrs.head) j.set("head", *note.attrs.head);
        if (ids) j.set("id", to_string(note.id));
        auto tie = [&](const char *key, const loia::Optional<TieLink> &link) {
            if (!link) return;
            if (!ids) {
                j.set(key, true);
                return;
            }
            loia::JsonObject link_obj = loia::JsonObject::sorted();
            link_obj.set("id", to_string(link->tie));
            if (link->other_note) link_obj.set("other_note", to_string(*link->other_note));
            j.set(key, Json(loia::move(link_obj)));
        };
        tie("incoming", note.incoming);
        tie("outgoing", note.outgoing);
        result.emplace_back(loia::move(j));
    }
    return Json(loia::move(result));
}

Json graces(const loia::Vec<GraceMusic> &group, bool ids, ReadPitchMode pitch_mode) {
    loia::JsonArray result;
    result.reserve(group.size());
    for (const auto &g : group) {
        loia::JsonObject j = loia::JsonObject::sorted();
        j.set("kind", grace_kind_token(g.kind));
        j.set("duration", format_fraction(g.written_duration));
        j.set("notes", notes(g.notes, ids, pitch_mode));
        if (ids) j.set("id", to_string(g.chord));
        result.emplace_back(loia::move(j));
    }
    return Json(loia::move(result));
}

void text_field(loia::JsonObject &j, loia::StrView key, const loia::Optional<loia::String> &text) {
    if (text && !text->empty()) j.set(key, *text);
}

// Kind names come from the same engine vocabulary as add_mark.
struct Body {
    loia::JsonObject &j;
    const Mark &mark;
    bool ids;

    void operator()(const DynamicMark &body) const {
        j.set("value", body.value);
        if (body.custom_text) j.set("custom_text", *body.custom_text);
    }

    void operator()(const FermataMark &body) const { j.set("symbol", body.symbol); }

    void operator()(const HarmonyMark &body) const { j.set("text", body.text); }

    void operator()(const TextMark &body) const {
        j.set("kind", text_kind_token(body.kind));
        j.set("text", body.text);
    }

    void operator()(const ArticulationMark &body) const { j.set("symbol", body.symbol); }

    void operator()(const LyricMark &body) const {
        j.set("verse", static_cast<i64>(body.verse.value_or(0)) + 1);
        j.set("text", body.text);
        if (body.syllabic != "single") j.set("syllabic", body.syllabic);
        if (body.melisma_ticks) j.set("melisma", format_fraction(*body.melisma_ticks));
    }

    void operator()(const ArpeggioMark &body) const { j.set("subtype", body.subtype); }

    void operator()(const TremoloMark &body) const {
        j.set("subtype", body.subtype);
        if (!body.two_chord) return;
        j.set("two_chord", true);
        if (!mark.end) return;
        j.set("end", position(mark.end->at, ids));
        if (ids && mark.end->event) j.set("end_event", to_string(*mark.end->event));
    }

    void operator()(const ClefMark &body) const { j.set("clef", body.clef); }

    void operator()(const BarlineMark &body) const { j.set("subtype", body.subtype); }

    void operator()(const SlurMark &body) const {
        line({});
        text_field(j, "direction", body.direction);
    }

    void operator()(const HairpinMark &body) const {
        line(body.subtype);
        if (body.niente) j.set("niente", true);
        text_field(j, "begin_text", body.begin_text);
        text_field(j, "continue_text", body.continue_text);
    }

    void operator()(const GlissandoMark &body) const {
        line(body.subtype);
        text_field(j, "text", body.text);
    }

    void operator()(const TrillMark &body) const { line(body.subtype); }

    void operator()(const OttavaMark &body) const {
        line(body.subtype);
        text_field(j, "begin_text", body.begin_text);
        text_field(j, "continue_text", body.continue_text);
        text_field(j, "end_text", body.end_text);
    }

    void operator()(const PedalMark &body) const { text_line(body); }

    void operator()(const TextLineMark &body) const { text_line(body); }

    void operator()(const OtherLineMark &body) const {
        j.set("type", body.type);
        line(body.subtype ? body.subtype->view() : loia::StrView{});
    }

private:
    void line(loia::StrView subtype) const {
        if (!subtype.empty()) j.set("subtype", subtype);
    }

    template <class Line>
    void text_line(const Line &body) const {
        text_field(j, "begin_text", body.begin_text);
        text_field(j, "continue_text", body.continue_text);
        text_field(j, "end_text", body.end_text);
        text_field(j, "begin_hook", body.begin_hook);
        text_field(j, "end_hook", body.end_hook);
    }
};

// Staff and voice appear only where the scope has them. An instrument-wide marking keeps the staff it is anchored on,
// which may lie outside the selected staves.
Json marking(const Mark &mark, bool ids) {
    const auto &at = mark.start.at;
    loia::JsonObject j = loia::JsonObject::sorted();
    j.set("offset", format_fraction(at.offset));
    j.set("scope", json_enum_name(mark.scope));
    if (mark.scope != MarkScope::SYSTEM && at.staff >= 0) j.set("staff", at.staff + 1);
    if (mark.scope == MarkScope::VOICE) j.set("voice", at.voice + 1);
    if (ids && mark.id) j.set("id", to_string(*mark.id));
    loia::JsonObject attachment = loia::JsonObject::sorted();
    if (ids && mark.start.event) attachment.set("event", to_string(*mark.start.event));
    if (const auto &g = mark.start.grace) {
        loia::JsonObject grace_obj = loia::JsonObject::sorted();
        grace_obj.set("side", g->after ? "after" : "before");
        grace_obj.set("ordinal", g->ordinal + 1);
        if (ids && g->chord) grace_obj.set("id", to_string(*g->chord));
        attachment.set("grace", Json(loia::move(grace_obj)));
    }
    if (!attachment.empty()) j.set("attachment", Json(loia::move(attachment)));
    j.set("type", mark_kind(mark.body).kind);
    loia::visit(Body{j, mark, ids}, mark.body);
    return Json(loia::move(j));
}

// The element an end attaches to: a line's note, else its grace chord, else its chord or rest.
loia::Optional<ElementId> anchor_element(const MarkAnchor &anchor) {
    if (!anchor.note && anchor.grace && anchor.grace->chord) return anchor.grace->chord;
    return anchor.event;
}

loia::JsonObject span(const Position &start, const Position &end, bool ids) {
    loia::JsonObject j = loia::JsonObject::sorted();
    j.set("start", position(start, ids));
    j.set("end", position(end, ids));
    return j;
}

} // namespace

Json music_events(const engrave::MusicWindow &w, bool ids, engrave::ReadPitchMode pitch_mode) {
    loia::JsonArray staves_arr;
    staves_arr.reserve(w.staves.size());
    loia::JsonArray tuplets_arr;
    tuplets_arr.reserve(w.tuplets.size());
    loia::JsonArray measures_arr;
    measures_arr.reserve(w.measures.size());
    loia::JsonArray spanners_arr;
    spanners_arr.reserve(w.spanners.size());
    loia::JsonArray voltas_arr;
    voltas_arr.reserve(w.voltas.size());

    HashMap<ElementId, int, ElementIdHash> tuplets;
    for (const auto &s : w.staves) {
        loia::JsonObject staff = loia::JsonObject::sorted();
        staff.reserve(10);
        if (!s.clef.empty()) staff.set("clef", s.clef);
        staff.set("instrument_id", s.instrument_id);
        staff.set("key", s.key);
        staff.set("part_name", s.part_name);
        staff.set("staff", s.staff + 1);
        staff.set("time_sig", format_fraction(s.time_sig, false));
        loia::JsonObject transpose = loia::JsonObject::sorted();
        transpose.reserve(2);
        transpose.set("chromatic", s.transpose.chromatic);
        transpose.set("diatonic", s.transpose.diatonic);
        staff.set("transpose", Json(loia::move(transpose)));
        staff.set("uses_drumset", s.uses_drumset);
        staff.set("written_key", s.written_key);
        staves_arr.emplace_back(loia::move(staff));
    }
    for (const auto &t : w.tuplets) {
        int number = static_cast<int>(tuplets.size() + 1);
        tuplets[t.id] = number;
        loia::JsonObject j = loia::JsonObject::sorted();
        j.reserve(ids ? 5 : 4);
        j.set("actual", t.actual);
        j.set("base_duration", format_fraction(t.base_duration));
        j.set("group", number);
        if (ids) j.set("id", to_string(t.id));
        j.set("normal", t.normal);
        tuplets_arr.emplace_back(loia::move(j));
    }
    for (const auto &m : w.measures) {
        loia::JsonObject bar = loia::JsonObject::sorted();
        bar.reserve(13);
        bar.set("duration", format_fraction(m.measure.duration));
        if (ids) bar.set("id", to_string(m.measure.id));
        if (m.layout_break) bar.set("layout_break", *m.layout_break);
        bar.set("measure", m.measure.index + 1);
        bar.set("pickup", m.measure.pickup);
        bar.set("printed_measure", m.measure.printed_measure);
        bar.set("repeat_count", m.repeat_count);
        bar.set("repeat_end", m.repeat_end);
        bar.set("repeat_start", m.repeat_start);
        bar.set("tick", format_fraction(m.measure.tick));
        loia::JsonArray sig_changes_arr;
        sig_changes_arr.reserve(m.signature_changes.size());
        for (const auto &s : m.signature_changes) {
            const auto common = loia::gcd(s.tick.den, m.measure.tick.den);
            const Fraction offset{s.tick.num * (m.measure.tick.den / common) - m.measure.tick.num * (s.tick.den / common),
                                  s.tick.den * (m.measure.tick.den / common)};
            loia::JsonObject j = loia::JsonObject::sorted();
            j.set("type", s.type);
            j.set("tick", format_fraction(s.tick));
            j.set("offset", format_fraction(offset));
            j.set("staff", detail::one_based(s.staff));
            j.set("key", s.key);
            if (s.written_key) j.set("written_key", *s.written_key);
            j.set("bpm", s.bpm);
            j.set("text", s.text);
            if (ids && s.id) j.set("id", to_string(*s.id));
            if (s.timesig) j.set("timesig", format_fraction(*s.timesig, false));
            sig_changes_arr.emplace_back(loia::move(j));
        }
        bar.set("signature_changes", Json(loia::move(sig_changes_arr)));
        if (!m.markings.empty()) {
            loia::JsonArray markings_arr;
            markings_arr.reserve(m.markings.size());
            for (const auto &mark : m.markings) markings_arr.push_back(marking(mark, ids));
            bar.set("markings", Json(loia::move(markings_arr)));
        }
        loia::JsonArray voices_arr;
        voices_arr.reserve(m.voices.size());
        for (const auto &v : m.voices) {
            loia::JsonArray events_arr;
            events_arr.reserve(v.events.size());
            for (const auto &e : v.events) {
                loia::JsonObject j = loia::JsonObject::sorted();
                j.reserve(ids ? 6 : 5);
                j.set("duration", format_fraction(e.written_duration));
                j.set("elapsed", format_fraction(e.elapsed_duration));
                if (ids) j.set("id", to_string(e.id));
                if (auto *rest = loia::get_if<RestMusic>(&e.body)) {
                    if (rest->measure_repeat_count) j.set("measure_repeat_count", *rest->measure_repeat_count);
                    j.set("measure_rest", rest->measure_rest);
                    j.set("offset", format_fraction(e.offset));
                    j.set("rest", true);
                } else {
                    const auto &chord = loia::get<ChordMusic>(e.body);
                    if (!chord.after.empty()) j.set("grace_after", graces(chord.after, ids, pitch_mode));
                    if (!chord.before.empty()) j.set("grace_before", graces(chord.before, ids, pitch_mode));
                    j.set("notes", notes(chord.notes, ids, pitch_mode));
                    j.set("offset", format_fraction(e.offset));
                }
                if (!e.tuplet_path.empty()) {
                    loia::JsonArray tuplet_path_arr;
                    tuplet_path_arr.reserve(e.tuplet_path.size());
                    for (auto id : e.tuplet_path) tuplet_path_arr.emplace_back(tuplets.at(id));
                    j.set("tuplet_path", Json(loia::move(tuplet_path_arr)));
                }
                events_arr.emplace_back(loia::move(j));
            }
            loia::JsonObject voice_obj = loia::JsonObject::sorted();
            voice_obj.reserve(3);
            voice_obj.set("events", Json(loia::move(events_arr)));
            voice_obj.set("staff", v.staff + 1);
            voice_obj.set("voice", v.voice + 1);
            voices_arr.emplace_back(loia::move(voice_obj));
        }
        bar.set("voices", Json(loia::move(voices_arr)));
        measures_arr.emplace_back(loia::move(bar));
    }
    for (const auto &line : w.spanners) {
        const auto &end = line.end ? *line.end : line.start;
        loia::JsonObject j = span(line.start.at, end.at, ids);
        j.set("type", mark_kind(line.body).kind);
        loia::visit(Body{j, line, ids}, line.body);
        if (ids) {
            if (line.id) j.set("id", to_string(*line.id));
            if (const auto element = anchor_element(line.start)) j.set("start_element", to_string(*element));
            if (const auto element = anchor_element(end)) j.set("end_element", to_string(*element));
        }
        spanners_arr.emplace_back(loia::move(j));
    }
    for (const auto &v : w.voltas) {
        loia::JsonObject j = span(v.start, v.end, ids);
        j.set("type", "Volta");
        if (ids) {
            j.set("id", to_string(v.id));
            j.set("start_element", to_string(v.start.measure));
            j.set("end_element", to_string(v.end.measure));
        }
        j.set("closed", v.closed);
        loia::JsonArray endings_arr;
        endings_arr.reserve(v.endings.size());
        for (int ending : v.endings) endings_arr.emplace_back(ending);
        j.set("endings", Json(loia::move(endings_arr)));
        voltas_arr.emplace_back(loia::move(j));
    }
    loia::JsonObject out = loia::JsonObject::sorted();
    out.reserve(5);
    out.set("measures", Json(loia::move(measures_arr)));
    out.set("spanners", Json(loia::move(spanners_arr)));
    out.set("staves", Json(loia::move(staves_arr)));
    out.set("tuplets", Json(loia::move(tuplets_arr)));
    out.set("voltas", Json(loia::move(voltas_arr)));
    return Json(loia::move(out));
}
} // namespace music::api
