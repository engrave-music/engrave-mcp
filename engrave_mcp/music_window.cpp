#include <cctype>
#include <cstdlib>
#include <numeric>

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
        auto divisor = std::gcd(f.num, f.den);
        f.num /= divisor;
        f.den /= divisor;
    }
    return base::format("{}/{}", f.num, f.den);
}

base::String spelling(SpelledPitch p) {
    base::String s(1, "CDEFGAB"[static_cast<int>(p.step)]);
    s.append(static_cast<usize>(std::abs(p.alter)), p.alter < 0 ? 'b' : '#');
    base::format_to(s, "{}", p.octave);
    return s;
}

Fraction add(Fraction a, Fraction b) {
    const auto common = std::gcd(a.den, b.den);
    return {a.num * (b.den / common) + b.num * (a.den / common), a.den * (b.den / common)};
}

Fraction multiply(Fraction a, Fraction b) {
    const auto g1 = std::gcd(a.num, b.den);
    const auto g2 = std::gcd(b.num, a.den);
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
        Json j = {{"measure", detail::one_based(p.measure_index)},
                  {"offset", to_std_sv(fraction(p.offset))},
                  {"staff", detail::one_based(p.staff)},
                  {"voice", detail::one_based(p.voice)}};
        if (ids) j["measure_id"] = to_std_sv(to_string(p.measure));
        return j;
    }

    base::String label(const Position &p) const {
        const auto where = track(p.staff, p.voice);
        const auto bar = p.measure_index >= 0 ? base::format("{}", static_cast<i64>(p.measure_index) + 1) : base::String("?");
        return base::format("{}@{}{}", bar, fraction(p.offset), where.empty() ? base::String{} : "(" + where + ")");
    }

    bool ids = false;
};

Json notes(const base::Vec<NoteMusic> &notes, bool ids, base::String &label) {
    Json result = make_array<Json>();
    for (const auto &note : notes) {
        Json j = make_object<Json>();
        base::String token;
        if (auto *pitch = std::get_if<PitchedNote>(&note.pitch)) {
            token = spelling(pitch->concert);
            j["concert"] = to_std_sv(token);
            j["written"] = to_std_sv(spelling(pitch->written));
            j["midi"] = pitch->midi;
        } else {
            const auto &drum = std::get<DrumNote>(note.pitch);
            token = base::format("d{}", drum.key);
            j["drum"] = drum.key;
            if (drum.kit_name) j["kit_name"] = to_std_sv(*drum.kit_name);
        }
        if (ids) j["id"] = to_std_sv(to_string(note.id));
        auto tie = [&](const char *key, const base::Optional<TieLink> &link) {
            if (!link) return;
            j[key] = true;
            if (ids) {
                j[key] = Json{{"id", to_std_sv(to_string(link->tie))}};
                if (link->other_note) j[key]["other_note"] = to_std_sv(to_string(*link->other_note));
            }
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
        json_push(result, base::move(j));
    }
    if (notes.size() > 1) label = "[" + label + "]";
    return result;
}

Json graces(const base::Vec<GraceMusic> &group, bool ids, base::String &label) {
    Json result = make_array<Json>();
    for (const auto &g : group) {
        base::String chord;
        const auto duration = fraction(g.written_duration);
        const auto kind = detail::grace_kind_name(g.kind);
        Json j = {{"kind", to_std_sv(kind)}, {"duration", to_std_sv(duration)}, {"notes", notes(g.notes, ids, chord)}};
        base::format_to(label, "{}({}:{}){} ", kind, chord, duration, id_tag(g.chord, ids));
        if (ids) j["id"] = to_std_sv(to_string(g.chord));
        json_push(result, base::move(j));
    }
    return result;
}

void payload(const DynamicMark &mark, Json &j, base::String &label, const Bars &) {
    j["type"] = "dynamic";
    j["value"] = to_std_sv(mark.value);
    label = is_token(mark.value) ? mark.value : "dynamic " + quote_text(mark.value);
    if (mark.custom_text) {
        j["custom_text"] = to_std_sv(*mark.custom_text);
        label += " " + quote_text(*mark.custom_text);
    }
}

void payload(const FermataMark &mark, Json &j, base::String &label, const Bars &) {
    j["type"] = "fermata";
    j["symbol"] = to_std_sv(mark.symbol);
    label = "fermata(" + mark.symbol + ")";
}

void payload(const HarmonyMark &mark, Json &j, base::String &label, const Bars &) {
    j["type"] = "harmony";
    j["text"] = to_std_sv(mark.text);
    label = "harmony " + quote_text(mark.text);
}

void payload(const TextMark &mark, Json &j, base::String &label, const Bars &) {
    base::StrView kind = "expression";
    if (mark.kind == TextMark::Kind::STAFF) kind = "staff_text";
    if (mark.kind == TextMark::Kind::SYSTEM) kind = "system_text";
    if (mark.kind == TextMark::Kind::REHEARSAL) kind = "rehearsal_mark";
    j["type"] = "text";
    j["kind"] = to_std_sv(kind);
    j["text"] = to_std_sv(mark.text);
    label = base::format("{} {}", kind, quote_text(mark.text));
}

void payload(const ArticulationMark &mark, Json &j, base::String &label, const Bars &) {
    j["type"] = "articulation";
    j["symbol"] = to_std_sv(mark.symbol);
    if (mark.ornament) j["ornament"] = true;
    label = (mark.ornament ? "ornament(" : "artic(") + mark.symbol + ")";
}

void payload(const LyricMark &mark, Json &j, base::String &label, const Bars &) {
    const auto verse = static_cast<i64>(mark.verse) + 1;
    j["type"] = "lyric";
    j["verse"] = verse;
    j["text"] = to_std_sv(mark.text);
    label = base::format("lyric[{}] {}", verse, quote_text(mark.text));
    if (mark.syllabic != "single") {
        j["syllabic"] = to_std_sv(mark.syllabic);
        label += " " + mark.syllabic;
    }
    if (mark.melisma_ticks) {
        const auto m = fraction(*mark.melisma_ticks);
        j["melisma"] = to_std_sv(m);
        label += " melisma=" + m;
    }
}

void payload(const ArpeggioMark &mark, Json &j, base::String &label, const Bars &) {
    j["type"] = "arpeggio";
    j["subtype"] = to_std_sv(mark.subtype);
    label = "arpeggio(" + mark.subtype + ")";
}

void payload(const TremoloMark &mark, Json &j, base::String &label, const Bars &bars) {
    j["type"] = "tremolo";
    j["subtype"] = to_std_sv(mark.subtype);
    label = "tremolo(" + mark.subtype + ")";
    if (!mark.two_chord) return;
    j["two_chord"] = true;
    if (mark.end) {
        j["end"] = bars.position(*mark.end);
        label += "-" + bars.label(*mark.end);
    }
    if (bars.ids && mark.end_event) j["end_event"] = to_std_sv(to_string(*mark.end_event));
}

void payload(const ClefMark &mark, Json &j, base::String &label, const Bars &) {
    j["type"] = "clef";
    j["clef"] = to_std_sv(mark.clef);
    label = "clef(" + mark.clef + ")";
}

void payload(const BarlineMark &mark, Json &j, base::String &label, const Bars &) {
    j["type"] = "barline";
    j["subtype"] = to_std_sv(mark.subtype);
    label = "barline(" + mark.subtype + ")";
}

// Staff and voice appear only where the scope has them. An instrument-wide marking keeps the staff it is anchored on,
// which may lie outside the selected staves.
Json marking(const MarkMusic &mark, const Bars &bars, base::String &label) {
    const bool ids = bars.ids;
    Json j = {{"offset", to_std_sv(fraction(mark.offset))}};
    base::String prefix;
    switch (mark.scope) {
        case MarkScope::SYSTEM: j["scope"] = "system"; break;
        case MarkScope::INSTRUMENT: {
            j["scope"] = "instrument";
            if (mark.staff >= 0) j["staff"] = mark.staff + 1;
            const auto anchor = track(mark.staff, -1);
            prefix = anchor.empty() ? base::String("inst ") : "inst(" + anchor + ") ";
            break;
        }
        case MarkScope::STAFF:
            j["scope"] = "staff";
            j["staff"] = mark.staff + 1;
            prefix = track(mark.staff, -1) + " ";
            break;
        case MarkScope::VOICE:
            j["scope"] = "voice";
            j["staff"] = mark.staff + 1;
            j["voice"] = mark.voice + 1;
            prefix = track(mark.staff, mark.voice) + " ";
            break;
    }
    if (ids && mark.id) j["id"] = to_std_sv(to_string(*mark.id));
    base::String grace;
    if (mark.attachment) {
        Json attachment = make_object<Json>();
        if (ids && mark.attachment->event) attachment["event"] = to_std_sv(to_string(*mark.attachment->event));
        if (const auto &g = mark.attachment->grace) {
            const auto side = g->after ? "after" : "before";
            attachment["grace"] = Json{{"side", side}, {"ordinal", g->ordinal + 1}};
            if (ids && g->chord) attachment["grace"]["id"] = to_std_sv(to_string(*g->chord));
            grace = base::format("grace({}:{}) ", side, g->ordinal + 1);
        }
        if (!attachment.get_object().empty()) j["attachment"] = base::move(attachment);
    }
    base::String body;
    std::visit([&](const auto &value) { payload(value, j, body, bars); }, mark.payload);
    label = base::format("{}@{} {}{}{}", prefix, fraction(mark.offset), grace, body, id_tag(mark.id, ids));
    return j;
}

void span_detail(const SpanDetail &d, Json &j, base::String &label) {
    if (d.direction) {
        j["direction"] = to_std_sv(*d.direction);
        label += " " + *d.direction;
    }
    if (d.niente) {
        j["niente"] = true;
        label += " niente";
    }
    const base::Pair<const char *, const base::Optional<base::String> *> text_fields[] = {
        {"text", &d.text}, {"begin_text", &d.begin_text}, {"continue_text", &d.continue_text}, {"end_text", &d.end_text}};
    for (const auto &[key, text] : text_fields) {
        if (!*text || (*text)->empty()) continue;
        j[key] = to_std_sv(**text);
        base::format_to(label, " {}={}", key, quote_text(**text));
    }
    const base::Pair<const char *, const base::Optional<base::String> *> hook_fields[] = {{"begin_hook", &d.begin_hook},
                                                                                          {"end_hook", &d.end_hook}};
    for (const auto &[key, hook] : hook_fields) {
        if (!*hook || (*hook)->empty()) continue;
        j[key] = to_std_sv(**hook);
        base::format_to(label, " {}={}", key, **hook);
    }
}
} // namespace

Json music_result(const engrave::MusicWindow &w, bool ids) {
    Json out = {{"ok", true},
                {"revision", to_std_sv(base::format("{}", w.revision))},
                {"score", w.score.excerpt ? "excerpt" : "master"},
                {"excerpt", w.score.excerpt ? Json(to_std_sv(to_string(*w.score.excerpt))) : Json(nullptr)}};
    Summary summary;
    if (w.score.excerpt) summary.append("Excerpt " + to_string(*w.score.excerpt) + "\n");
    for (const auto *key : {"staves", "measures", "tuplets", "spanners", "voltas"}) out[key] = make_array<Json>();
    Bars bars{.ids = ids};
    HashMap<base::String, int> tuplets;
    for (const auto &s : w.staves) {
        const auto clef = s.clef.empty() ? base::String{} : " clef=" + s.clef;
        summary.append(
            base::format("Staff {} {}{} time={} key={}\n", s.staff + 1, escape_text(s.part_name), clef, fraction(s.time_sig, true), s.key));
        Json staff = {{"staff", s.staff + 1},
                      {"part_name", to_std_sv(s.part_name)},
                      {"instrument_id", to_std_sv(s.instrument_id)},
                      {"time_sig", to_std_sv(fraction(s.time_sig, true))},
                      {"key", s.key},
                      {"uses_drumset", s.uses_drumset},
                      {"transpose", {{"diatonic", s.transpose.diatonic}, {"chromatic", s.transpose.chromatic}}}};
        if (!s.clef.empty()) staff["clef"] = to_std_sv(s.clef);
        json_push(out["staves"], base::move(staff));
    }
    for (const auto &t : w.tuplets) {
        int number = static_cast<int>(tuplets.size() + 1);
        const auto tid = to_string(t.id);
        tuplets[tid] = number;
        Json j = {{"group", number}, {"actual", t.actual}, {"normal", t.normal}, {"base_duration", to_std_sv(fraction(t.base_duration))}};
        if (ids) j["id"] = to_std_sv(tid);
        json_push(out["tuplets"], base::move(j));
    }
    for (const auto &m : w.measures) {
        Json bar = {{"measure", m.measure.index + 1},
                    {"tick", to_std_sv(fraction(m.measure.tick))},
                    {"duration", to_std_sv(fraction(m.measure.duration))},
                    {"repeat_start", m.repeat_start},
                    {"repeat_end", m.repeat_end},
                    {"repeat_count", m.repeat_count},
                    {"voices", make_array<Json>()},
                    {"signature_changes", make_array<Json>()}};
        if (ids) bar["id"] = to_std_sv(to_string(m.measure.id));
        summary.append(base::format("Bar {}{} len={}", m.measure.index + 1, id_tag(m.measure.id, ids), fraction(m.measure.duration)));
        if (m.repeat_start) summary.append(" |:");
        for (const auto &s : m.signature_changes) {
            Json j = {{"type", to_std_sv(s.type)},
                      {"tick", to_std_sv(fraction(s.tick))},
                      {"staff", detail::one_based(s.staff)},
                      {"key", s.key},
                      {"bpm", s.bpm},
                      {"text", to_std_sv(s.text)}};
            if (ids && s.id) j["id"] = to_std_sv(to_string(*s.id));
            const auto offset = fraction(add(s.tick, {-m.measure.tick.num, m.measure.tick.den}));
            const auto tag = id_tag(s.id, ids);
            if (s.timesig) {
                const auto ts = fraction(*s.timesig, true);
                j["timesig"] = to_std_sv(ts);
                summary.append(base::format(" time(s{})={}@{}{}", s.staff + 1, ts, offset, tag));
            } else if (s.type == "KeySig") {
                summary.append(base::format(" key(s{})={}@{}{}", s.staff + 1, s.key, offset, tag));
            } else if (s.type == "Tempo") {
                const auto words = s.text.empty() ? base::String{} : quote_text(s.text) + " ";
                summary.append(base::format(" tempo={}{}bpm@{}{}", words, s.bpm, offset, tag));
            }
            json_push(bar["signature_changes"], base::move(j));
        }
        // The repeat end closes the last voice line, or the Bar line when no voice is selected, never the marks line.
        const auto repeat_end =
            !m.repeat_end ? base::String{} : (m.repeat_count > 2 ? base::format(" :|x{}", m.repeat_count) : base::String(" :|"));
        if (m.voices.empty()) summary.append(repeat_end);
        if (!m.markings.empty()) {
            bar["markings"] = make_array<Json>();
            summary.append("\n  marks:");
            const char *separator = " ";
            for (const auto &mark : m.markings) {
                base::String label;
                json_push(bar["markings"], marking(mark, bars, label));
                summary.append(separator + label);
                separator = " \xc2\xb7 ";
            }
        }
        for (const auto &v : m.voices) {
            Json voice = {{"staff", v.staff + 1}, {"voice", v.voice + 1}, {"events", make_array<Json>()}};
            summary.append(base::format("\n  s{}v{}", v.staff + 1, v.voice + 1));
            Fraction end;
            base::Vec<ElementId> open_tuplets;
            for (const auto &e : v.events) {
                const auto offset_str = fraction(e.offset);
                const auto written_str = fraction(e.written_duration);
                const auto elapsed_str = fraction(e.elapsed_duration);
                Json j = {{"offset", to_std_sv(offset_str)}, {"duration", to_std_sv(written_str)}, {"elapsed", to_std_sv(elapsed_str)}};
                base::String token;
                base::String before, after;
                if (ids) j["id"] = to_std_sv(to_string(e.id));
                if (auto *rest = std::get_if<RestMusic>(&e.body)) {
                    token = "r";
                    j["rest"] = true;
                    j["measure_rest"] = rest->measure_rest;
                    if (rest->measure_repeat_count) {
                        j["measure_repeat_count"] = *rest->measure_repeat_count;
                        token = base::format("repeat({})", *rest->measure_repeat_count);
                    }
                } else {
                    const auto &chord = std::get<ChordMusic>(e.body);
                    j["notes"] = notes(chord.notes, ids, token);
                    if (!chord.before.empty()) j["grace_before"] = graces(chord.before, ids, before);
                    if (!chord.after.empty()) j["grace_after"] = graces(chord.after, ids, after);
                }
                if (!e.tuplet_path.empty()) {
                    j["tuplet_path"] = make_array<Json>();
                    for (auto id : e.tuplet_path) json_push(j["tuplet_path"], tuplets.at(to_string(id)));
                }
                usize shared = 0;
                const usize max_shared = base::min(open_tuplets.size(), e.tuplet_path.size());
                while (shared < max_shared && open_tuplets[shared] == e.tuplet_path[shared]) ++shared;
                summary.append(base::String(open_tuplets.size() - shared, ')'));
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
                json_push(voice["events"], base::move(j));
            }
            summary.append(base::String(open_tuplets.size(), ')'));
            json_push(bar["voices"], base::move(voice));
        }
        if (!m.voices.empty()) summary.append(repeat_end);
        summary.append("\n");
        json_push(out["measures"], base::move(bar));
    }
    const auto first_bar = w.measures.empty() ? 0 : w.measures.front().measure.index;
    auto span = [&](const SpanMusic &s, base::String &label) {
        Json j = {{"type", to_std_sv(s.type)}, {"start", bars.position(s.start)}, {"end", bars.position(s.end)}};
        if (s.subtype) j["subtype"] = to_std_sv(*s.subtype);
        if (ids) {
            j["id"] = to_std_sv(to_string(s.id));
            if (s.start_element) j["start_element"] = to_std_sv(to_string(*s.start_element));
            if (s.end_element) j["end_element"] = to_std_sv(to_string(*s.end_element));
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
        json_push(out["spanners"], span(s, label));
        summary.append(separator + label);
        separator = " \xc2\xb7 ";
    }
    if (!w.spanners.empty()) summary.append("\n");
    separator = " ";
    if (!w.voltas.empty()) summary.append("Voltas:");
    for (const auto &v : w.voltas) {
        base::String label;
        Json j = span(v.span, label);
        j["closed"] = v.closed;
        j["endings"] = make_array<Json>();
        for (int ending : v.endings) json_push(j["endings"], ending);
        summary.append(
            base::format("{}{} endings={}{}", separator, label, base::StrView(dump_json(j["endings"])), v.closed ? " closed" : " open"));
        separator = " \xc2\xb7 ";
        json_push(out["voltas"], base::move(j));
    }
    if (summary.text.ends_with('\n')) summary.text.pop_back();
    out["summary"] = to_std_sv(summary.text);
    return out;
}
} // namespace music::api
