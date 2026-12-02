#include <cctype>
#include <cstdlib>

#include <base/algo.h>
#include <base/fmt.h>
#include <base/optional.h>
#include <base/str_view.h>
#include <base/string.h>
#include <base/utility.h>
#include <base/vec.h>

#include "api_json_internal.h"
#include "containers.h"
#include "phrase.h"
#include "types.h"
#include "utf8_text.h"

namespace music::api {
namespace {
using namespace engrave;

base::String fraction(Fraction f, bool meter = false) {
    if (!meter) {
        if (!f.num) return "0";
        auto divisor = base::gcd(f.num, f.den);
        f.num /= divisor;
        f.den /= divisor;
    }
    return base::format("{}/{}", f.num, f.den);
}

base::String spelling(SpelledPitch p) {
    base::String s = base::String::repeated("CDEFGAB"[static_cast<int>(p.step)], 1);
    s.append_repeated(p.alter < 0 ? 'b' : '#', static_cast<usize>(std::abs(p.alter)));
    base::format_to(s, "{}", p.octave);
    return s;
}

Fraction add(Fraction a, Fraction b) {
    const auto common = base::gcd(a.den, b.den);
    return {a.num * (b.den / common) + b.num * (a.den / common), a.den * (b.den / common)};
}

Fraction multiply(Fraction a, Fraction b) {
    const auto g1 = base::gcd(a.num, b.den);
    const auto g2 = base::gcd(b.num, a.den);
    return {(a.num / g1) * (b.num / g2), (a.den / g2) * (b.den / g1)};
}

base::String id_tag(ElementId id, bool ids) { return ids ? "#" + to_string(id) : base::String{}; }

base::String id_tag(const base::Optional<ElementId> &id, bool ids) { return id ? id_tag(*id, ids) : base::String{}; }

// User-authored text is always quoted and escaped in the summary, so it can never start a line such as a fake "Bar".
base::String quote_text(base::StrView text) { return '"' + escape_text(text, '"') + '"'; }

bool is_token(base::StrView text) {
    return !text.empty() && base::all_of(text.begin(), text.end(), [](char c) {
        const auto uc = static_cast<unsigned char>(c);
        return std::isalnum(uc) || uc == '_';
    });
}

// "s1v2", "s1" or "" for whichever of the staff and voice indices is set.
base::String track(int staff, int voice) {
    base::String out;
    if (staff >= 0) base::format_to(out, "s{}", staff + 1);
    if (voice >= 0) base::format_to(out, "v{}", voice + 1);
    return out;
}

struct Summary {
    void append(base::StrView part) {
        if (truncated) return;
        // Serialization replaces each invalid byte with a 3-byte U+FFFD, so repair before measuring against the cap.
        base::String repaired;
        if (!valid_utf8(part)) {
            repaired = replace_invalid_utf8(part);
            part = repaired.view();
        }
        constexpr base::StrView marker = "\n... [truncated]";
        constexpr usize limit = 32768;
        if (part.size() <= limit - text.size()) {
            text += part;
        } else {
            const auto room = limit - marker.size();
            if (text.size() > room) text.resize(utf8_prefix(text, room));
            text += part.substr(0, utf8_prefix(part, room - text.size()));
            text += marker;
            truncated = true;
        }
    }

    base::String text;
    bool truncated = false;
};

// The engine numbers an endpoint's bar in the selected score even outside the window; -1 means that score lacks the bar.
struct Bars {
    Json position(const Position &p) const {
        base::JsonObject j = base::JsonObject::sorted();
        j.set("measure", detail::one_based(p.measure_index));
        j.set("offset", fraction(p.offset));
        j.set("staff", detail::one_based(p.staff));
        j.set("voice", detail::one_based(p.voice));
        if (ids) j.set("measure_id", to_string(p.measure));
        return Json(base::move(j));
    }

    base::String label(const Position &p) const {
        const auto where = track(p.staff, p.voice);
        const auto bar = p.measure_index >= 0 ? base::format("{}", static_cast<i64>(p.measure_index) + 1) : base::String("?");
        return base::format("{}@{}{}", bar, fraction(p.offset), where.empty() ? base::String{} : "(" + where + ")");
    }

    bool ids = false;
};

Json notes(const base::Vec<NoteMusic> &notes, bool ids, base::String &label) {
    base::JsonArray result;
    result.reserve(notes.size());
    for (const auto &note : notes) {
        base::JsonObject j = base::JsonObject::sorted();
        base::String token;
        if (auto *pitch = std::get_if<PitchedNote>(&note.pitch)) {
            token = spelling(pitch->concert);
            j.set("concert", token);
            j.set("written", spelling(pitch->written));
            j.set("midi", pitch->midi);
        } else {
            const auto &drum = std::get<DrumNote>(note.pitch);
            token = base::format("d{}", drum.key);
            j.set("drum", drum.key);
            if (drum.kit_name) j.set("kit_name", *drum.kit_name);
        }
        if (ids) j.set("id", to_string(note.id));
        auto tie = [&](const char *key, const base::Optional<TieLink> &link) {
            if (!link) return;
            if (!ids) {
                j.set(key, true);
                return;
            }
            base::JsonObject link_obj = base::JsonObject::sorted();
            link_obj.set("id", to_string(link->tie));
            if (link->other_note) link_obj.set("other_note", to_string(*link->other_note));
            j.set(key, Json(base::move(link_obj)));
        };
        tie("incoming", note.incoming);
        tie("outgoing", note.outgoing);
        if (note.incoming) {
            token = (ids ? "~" + id_tag(note.incoming->tie, true) + ":" : base::String("~")) + token;
        }
        token += id_tag(note.id, ids);
        if (note.outgoing) token += "~" + id_tag(note.outgoing->tie, ids);
        if (!label.empty()) label += " ";
        label += token;
        result.emplace_back(base::move(j));
    }
    if (notes.size() > 1) label = "[" + label + "]";
    return Json(base::move(result));
}

Json graces(const base::Vec<GraceMusic> &group, bool ids, base::String &label) {
    base::JsonArray result;
    result.reserve(group.size());
    for (const auto &g : group) {
        base::String chord;
        const auto duration = fraction(g.written_duration);
        const auto kind = detail::grace_kind_name(g.kind);
        base::JsonObject j = base::JsonObject::sorted();
        j.set("kind", kind);
        j.set("duration", duration);
        j.set("notes", notes(g.notes, ids, chord));
        base::format_to(label, "{}({}:{}){} ", kind, chord, duration, id_tag(g.chord, ids));
        if (ids) j.set("id", to_string(g.chord));
        result.emplace_back(base::move(j));
    }
    return Json(base::move(result));
}

void payload(const DynamicMark &mark, base::JsonObject &j, base::String &label, const Bars &) {
    j.set("type", "dynamic");
    j.set("value", mark.value);
    label = is_token(mark.value) ? mark.value : "dynamic " + quote_text(mark.value);
    if (mark.custom_text) {
        j.set("custom_text", *mark.custom_text);
        label += " " + quote_text(*mark.custom_text);
    }
}

void payload(const FermataMark &mark, base::JsonObject &j, base::String &label, const Bars &) {
    j.set("type", "fermata");
    j.set("symbol", mark.symbol);
    label = "fermata(" + mark.symbol + ")";
}

void payload(const HarmonyMark &mark, base::JsonObject &j, base::String &label, const Bars &) {
    j.set("type", "harmony");
    j.set("text", mark.text);
    label = "harmony " + quote_text(mark.text);
}

void payload(const TextMark &mark, base::JsonObject &j, base::String &label, const Bars &) {
    base::StrView kind = "expression";
    if (mark.kind == TextMark::Kind::STAFF) kind = "staff_text";
    if (mark.kind == TextMark::Kind::SYSTEM) kind = "system_text";
    if (mark.kind == TextMark::Kind::REHEARSAL) kind = "rehearsal_mark";
    j.set("type", "text");
    j.set("kind", kind);
    j.set("text", mark.text);
    label = base::format("{} {}", kind, quote_text(mark.text));
}

void payload(const ArticulationMark &mark, base::JsonObject &j, base::String &label, const Bars &) {
    j.set("type", "articulation");
    j.set("symbol", mark.symbol);
    if (mark.ornament) j.set("ornament", true);
    label = (mark.ornament ? "ornament(" : "artic(") + mark.symbol + ")";
}

void payload(const LyricMark &mark, base::JsonObject &j, base::String &label, const Bars &) {
    const auto verse = static_cast<i64>(mark.verse) + 1;
    j.set("type", "lyric");
    j.set("verse", verse);
    j.set("text", mark.text);
    label = base::format("lyric[{}] {}", verse, quote_text(mark.text));
    if (mark.syllabic != "single") {
        j.set("syllabic", mark.syllabic);
        label += " " + mark.syllabic;
    }
    if (mark.melisma_ticks) {
        const auto m = fraction(*mark.melisma_ticks);
        j.set("melisma", m);
        label += " melisma=" + m;
    }
}

void payload(const ArpeggioMark &mark, base::JsonObject &j, base::String &label, const Bars &) {
    j.set("type", "arpeggio");
    j.set("subtype", mark.subtype);
    label = "arpeggio(" + mark.subtype + ")";
}

void payload(const TremoloMark &mark, base::JsonObject &j, base::String &label, const Bars &bars) {
    j.set("type", "tremolo");
    j.set("subtype", mark.subtype);
    label = "tremolo(" + mark.subtype + ")";
    if (!mark.two_chord) return;
    j.set("two_chord", true);
    if (mark.end) {
        j.set("end", bars.position(*mark.end));
        label += "-" + bars.label(*mark.end);
    }
    if (bars.ids && mark.end_event) j.set("end_event", to_string(*mark.end_event));
}

void payload(const ClefMark &mark, base::JsonObject &j, base::String &label, const Bars &) {
    j.set("type", "clef");
    j.set("clef", mark.clef);
    label = "clef(" + mark.clef + ")";
}

void payload(const BarlineMark &mark, base::JsonObject &j, base::String &label, const Bars &) {
    j.set("type", "barline");
    j.set("subtype", mark.subtype);
    label = "barline(" + mark.subtype + ")";
}

// Staff and voice appear only where the scope has them. An instrument-wide marking keeps the staff it is anchored on,
// which may lie outside the selected staves.
Json marking(const MarkMusic &mark, const Bars &bars, base::String &label) {
    const bool ids = bars.ids;
    base::JsonObject j = base::JsonObject::sorted();
    j.set("offset", fraction(mark.offset));
    base::String prefix;
    switch (mark.scope) {
        case MarkScope::SYSTEM: j.set("scope", "system"); break;
        case MarkScope::INSTRUMENT: {
            j.set("scope", "instrument");
            if (mark.staff >= 0) j.set("staff", mark.staff + 1);
            const auto anchor = track(mark.staff, -1);
            prefix = anchor.empty() ? base::String("inst ") : "inst(" + anchor + ") ";
            break;
        }
        case MarkScope::STAFF:
            j.set("scope", "staff");
            j.set("staff", mark.staff + 1);
            prefix = track(mark.staff, -1) + " ";
            break;
        case MarkScope::VOICE:
            j.set("scope", "voice");
            j.set("staff", mark.staff + 1);
            j.set("voice", mark.voice + 1);
            prefix = track(mark.staff, mark.voice) + " ";
            break;
    }
    if (ids && mark.id) j.set("id", to_string(*mark.id));
    base::String grace;
    if (mark.attachment) {
        base::JsonObject attachment = base::JsonObject::sorted();
        if (ids && mark.attachment->event) attachment.set("event", to_string(*mark.attachment->event));
        if (const auto &g = mark.attachment->grace) {
            const auto side = g->after ? "after" : "before";
            base::JsonObject grace_obj = base::JsonObject::sorted();
            grace_obj.set("side", side);
            grace_obj.set("ordinal", g->ordinal + 1);
            if (ids && g->chord) grace_obj.set("id", to_string(*g->chord));
            attachment.set("grace", Json(base::move(grace_obj)));
            grace = base::format("grace({}:{}) ", side, g->ordinal + 1);
        }
        if (!attachment.empty()) j.set("attachment", Json(base::move(attachment)));
    }
    base::String body;
    std::visit([&](const auto &value) { payload(value, j, body, bars); }, mark.payload);
    label = base::format("{}@{} {}{}{}", prefix, fraction(mark.offset), grace, body, id_tag(mark.id, ids));
    return Json(base::move(j));
}

void span_detail(const SpanDetail &d, base::JsonObject &j, base::String &label) {
    if (d.direction) {
        j.set("direction", *d.direction);
        label += " " + *d.direction;
    }
    if (d.niente) {
        j.set("niente", true);
        label += " niente";
    }
    const base::Pair<const char *, const base::Optional<base::String> *> text_fields[] = {
        {"text", &d.text}, {"begin_text", &d.begin_text}, {"continue_text", &d.continue_text}, {"end_text", &d.end_text}};
    for (const auto &[key, text] : text_fields) {
        if (!*text || (*text)->empty()) continue;
        j.set(key, **text);
        base::format_to(label, " {}={}", key, quote_text(**text));
    }
    const base::Pair<const char *, const base::Optional<base::String> *> hook_fields[] = {{"begin_hook", &d.begin_hook},
                                                                                          {"end_hook", &d.end_hook}};
    for (const auto &[key, hook] : hook_fields) {
        if (!*hook || (*hook)->empty()) continue;
        j.set(key, **hook);
        base::format_to(label, " {}={}", key, **hook);
    }
}
} // namespace

Json music_result(const engrave::MusicWindow &w, bool ids) {
    Summary summary;
    if (w.score.excerpt) summary.append("Excerpt " + to_string(*w.score.excerpt) + "\n");
    base::JsonArray staves_arr;
    staves_arr.reserve(w.staves.size());
    base::JsonArray tuplets_arr;
    tuplets_arr.reserve(w.tuplets.size());
    base::JsonArray measures_arr;
    measures_arr.reserve(w.measures.size());
    base::JsonArray spanners_arr;
    spanners_arr.reserve(w.spanners.size());
    base::JsonArray voltas_arr;
    voltas_arr.reserve(w.voltas.size());

    Bars bars{.ids = ids};
    HashMap<base::String, int> tuplets;
    for (const auto &s : w.staves) {
        const auto clef = s.clef.empty() ? base::String{} : " clef=" + s.clef;
        summary.append(
            base::format("Staff {} {}{} time={} key={}\n", s.staff + 1, escape_text(s.part_name), clef, fraction(s.time_sig, true), s.key));
        base::JsonObject staff = base::JsonObject::sorted();
        staff.set("staff", s.staff + 1);
        staff.set("part_name", s.part_name);
        staff.set("instrument_id", s.instrument_id);
        staff.set("time_sig", fraction(s.time_sig, true));
        staff.set("key", s.key);
        staff.set("uses_drumset", s.uses_drumset);
        base::JsonObject transpose = base::JsonObject::sorted();
        transpose.set("chromatic", s.transpose.chromatic);
        transpose.set("diatonic", s.transpose.diatonic);
        staff.set("transpose", Json(base::move(transpose)));
        if (!s.clef.empty()) staff.set("clef", s.clef);
        staves_arr.emplace_back(base::move(staff));
    }
    for (const auto &t : w.tuplets) {
        int number = static_cast<int>(tuplets.size() + 1);
        const auto tid = to_string(t.id);
        tuplets[tid] = number;
        base::JsonObject j = base::JsonObject::sorted();
        j.set("group", number);
        j.set("actual", t.actual);
        j.set("normal", t.normal);
        j.set("base_duration", fraction(t.base_duration));
        if (ids) j.set("id", tid);
        tuplets_arr.emplace_back(base::move(j));
    }
    for (const auto &m : w.measures) {
        base::JsonObject bar = base::JsonObject::sorted();
        bar.set("measure", m.measure.index + 1);
        bar.set("tick", fraction(m.measure.tick));
        bar.set("duration", fraction(m.measure.duration));
        bar.set("repeat_start", m.repeat_start);
        bar.set("repeat_end", m.repeat_end);
        bar.set("repeat_count", m.repeat_count);
        if (ids) bar.set("id", to_string(m.measure.id));

        summary.append(base::format("Bar {}{} len={}", m.measure.index + 1, id_tag(m.measure.id, ids), fraction(m.measure.duration)));
        if (m.repeat_start) summary.append(" |:");
        base::JsonArray sig_changes_arr;
        sig_changes_arr.reserve(m.signature_changes.size());
        for (const auto &s : m.signature_changes) {
            base::JsonObject j = base::JsonObject::sorted();
            j.set("type", s.type);
            j.set("tick", fraction(s.tick));
            j.set("staff", detail::one_based(s.staff));
            j.set("key", s.key);
            j.set("bpm", s.bpm);
            j.set("text", s.text);
            if (ids && s.id) j.set("id", to_string(*s.id));
            const auto offset = fraction(add(s.tick, {-m.measure.tick.num, m.measure.tick.den}));
            const auto tag = id_tag(s.id, ids);
            if (s.timesig) {
                const auto ts = fraction(*s.timesig, true);
                j.set("timesig", ts);
                summary.append(base::format(" time(s{})={}@{}{}", s.staff + 1, ts, offset, tag));
            } else if (s.type == "KeySig") {
                summary.append(base::format(" key(s{})={}@{}{}", s.staff + 1, s.key, offset, tag));
            } else if (s.type == "Tempo") {
                const auto words = s.text.empty() ? base::String{} : quote_text(s.text) + " ";
                summary.append(base::format(" tempo={}{}bpm@{}{}", words, s.bpm, offset, tag));
            }
            sig_changes_arr.emplace_back(base::move(j));
        }
        bar.set("signature_changes", Json(base::move(sig_changes_arr)));
        // The repeat end closes the last voice line, or the Bar line when no voice is selected, never the marks line.
        const auto repeat_end =
            !m.repeat_end ? base::String{} : (m.repeat_count > 2 ? base::format(" :|x{}", m.repeat_count) : base::String(" :|"));
        if (m.voices.empty()) summary.append(repeat_end);
        if (!m.markings.empty()) {
            base::JsonArray markings_arr;
            markings_arr.reserve(m.markings.size());
            summary.append("\n  marks:");
            const char *separator = " ";
            for (const auto &mark : m.markings) {
                base::String label;
                markings_arr.push_back(marking(mark, bars, label));
                summary.append(separator + label);
                separator = " \xc2\xb7 ";
            }
            bar.set("markings", Json(base::move(markings_arr)));
        }
        base::JsonArray voices_arr;
        voices_arr.reserve(m.voices.size());
        for (const auto &v : m.voices) {
            base::JsonArray events_arr;
            events_arr.reserve(v.events.size());
            summary.append(base::format("\n  s{}v{}", v.staff + 1, v.voice + 1));
            Fraction end;
            base::Vec<ElementId> open_tuplets;
            for (const auto &e : v.events) {
                const auto offset_str = fraction(e.offset);
                const auto written_str = fraction(e.written_duration);
                const auto elapsed_str = fraction(e.elapsed_duration);
                base::JsonObject j = base::JsonObject::sorted();
                j.set("offset", offset_str);
                j.set("duration", written_str);
                j.set("elapsed", elapsed_str);
                base::String token;
                base::String before, after;
                if (ids) j.set("id", to_string(e.id));
                if (auto *rest = std::get_if<RestMusic>(&e.body)) {
                    token = "r";
                    j.set("rest", true);
                    j.set("measure_rest", rest->measure_rest);
                    if (rest->measure_repeat_count) {
                        j.set("measure_repeat_count", *rest->measure_repeat_count);
                        token = base::format("repeat({})", *rest->measure_repeat_count);
                    }
                } else {
                    const auto &chord = std::get<ChordMusic>(e.body);
                    j.set("notes", notes(chord.notes, ids, token));
                    if (!chord.before.empty()) j.set("grace_before", graces(chord.before, ids, before));
                    if (!chord.after.empty()) j.set("grace_after", graces(chord.after, ids, after));
                }
                if (!e.tuplet_path.empty()) {
                    base::JsonArray tuplet_path_arr;
                    tuplet_path_arr.reserve(e.tuplet_path.size());
                    for (auto id : e.tuplet_path) tuplet_path_arr.emplace_back(tuplets.at(to_string(id)));
                    j.set("tuplet_path", Json(base::move(tuplet_path_arr)));
                }
                usize shared = 0;
                const usize max_shared = base::min(open_tuplets.size(), e.tuplet_path.size());
                while (shared < max_shared && open_tuplets[shared] == e.tuplet_path[shared]) ++shared;
                summary.append(base::String::repeated(')', open_tuplets.size() - shared));
                summary.append(" ");
                if (e.offset != end) summary.append("@" + offset_str + " ");
                for (usize depth = shared; depth < e.tuplet_path.size(); ++depth) {
                    const auto &group = w.tuplets[tuplets.at(to_string(e.tuplet_path[depth])) - 1];
                    summary.append(base::format("{}:{}{}(", group.actual, group.normal, id_tag(group.id, ids)));
                }
                summary.append(base::format("{}{}:{}{}", before, token, written_str, id_tag(e.id, ids)));
                if (!after.empty()) {
                    summary.append(" ");
                    summary.append(after.view().substr(0, after.size() - 1));
                }
                Fraction expected = e.written_duration;
                for (auto id : e.tuplet_path) {
                    const auto &group = w.tuplets[tuplets.at(to_string(id)) - 1];
                    expected = multiply(expected, {group.normal, group.actual});
                }
                if (expected != e.elapsed_duration) {
                    summary.append("(elapsed=" + elapsed_str + ")");
                }
                end = add(e.offset, e.elapsed_duration);
                open_tuplets = e.tuplet_path;
                events_arr.emplace_back(base::move(j));
            }
            summary.append(base::String::repeated(')', open_tuplets.size()));
            base::JsonObject voice_obj = base::JsonObject::sorted();
            voice_obj.set("events", Json(base::move(events_arr)));
            voice_obj.set("staff", v.staff + 1);
            voice_obj.set("voice", v.voice + 1);
            voices_arr.emplace_back(base::move(voice_obj));
        }
        bar.set("voices", Json(base::move(voices_arr)));
        if (!m.voices.empty()) summary.append(repeat_end);
        summary.append("\n");
        measures_arr.emplace_back(base::move(bar));
    }
    const auto first_bar = w.measures.empty() ? 0 : w.measures.front().measure.index;
    auto span = [&](const SpanMusic &s, base::String &label) {
        base::JsonObject j = base::JsonObject::sorted();
        j.set("type", s.type);
        j.set("start", bars.position(s.start));
        j.set("end", bars.position(s.end));
        if (s.subtype) j.set("subtype", *s.subtype);
        if (ids) {
            j.set("id", to_string(s.id));
            if (s.start_element) j.set("start_element", to_string(*s.start_element));
            if (s.end_element) j.set("end_element", to_string(*s.end_element));
        }
        const bool continued = s.start.measure_index >= 0 && s.start.measure_index < first_bar;
        const auto type = s.subtype ? s.type + "(" + *s.subtype + ")" : s.type;
        label =
            base::format("{}{}{} {}-{}", continued ? "\xe2\x86\x90" : "", type, id_tag(s.id, ids), bars.label(s.start), bars.label(s.end));
        if (s.detail) span_detail(*s.detail, j, label);
        return j;
    };
    // Items are joined like marks: so the space-separated details of one spanner cannot read as the next one.
    const char *separator = " ";
    if (!w.spanners.empty()) summary.append("Spanners:");
    for (const auto &s : w.spanners) {
        base::String label;
        spanners_arr.emplace_back(span(s, label));
        summary.append(separator + label);
        separator = " \xc2\xb7 ";
    }
    if (!w.spanners.empty()) summary.append("\n");
    separator = " ";
    if (!w.voltas.empty()) summary.append("Voltas:");
    for (const auto &v : w.voltas) {
        base::String label;
        base::JsonObject j = span(v.span, label);
        j.set("closed", v.closed);
        base::JsonArray endings_arr;
        endings_arr.reserve(v.endings.size());
        for (int ending : v.endings) endings_arr.emplace_back(ending);
        Json endings_json(base::move(endings_arr));
        summary.append(base::format("{}{} endings={}{}", separator, label, base::StrView(music::dump_json(endings_json)),
                                    v.closed ? " closed" : " open"));
        j.set("endings", base::move(endings_json));
        separator = " \xc2\xb7 ";
        voltas_arr.emplace_back(base::move(j));
    }
    if (summary.text.ends_with('\n')) summary.text.pop_back();
    base::JsonObject out = base::JsonObject::sorted();
    out.set("excerpt", w.score.excerpt ? Json(to_string(*w.score.excerpt)) : Json(nullptr));
    out.set("measures", Json(base::move(measures_arr)));
    out.set("ok", true);
    out.set("revision", base::format("{}", w.revision));
    out.set("score", w.score.excerpt ? "excerpt" : "master");
    out.set("spanners", Json(base::move(spanners_arr)));
    out.set("staves", Json(base::move(staves_arr)));
    out.set("summary", base::move(summary.text));
    out.set("tuplets", Json(base::move(tuplets_arr)));
    out.set("voltas", Json(base::move(voltas_arr)));
    return Json(base::move(out));
}
} // namespace music::api
