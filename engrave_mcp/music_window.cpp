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

loia::String spelling(SpelledPitch p) {
    loia::String s = loia::String::repeated("CDEFGAB"[static_cast<int>(p.step)], 1);
    s.append_repeated(p.alter < 0 ? 'b' : '#', static_cast<usize>(p.alter < 0 ? -p.alter : p.alter));
    loia::format_to(s, "{}", p.octave);
    return s;
}

Fraction add(Fraction a, Fraction b) {
    const auto common = loia::gcd(a.den, b.den);
    return {a.num * (b.den / common) + b.num * (a.den / common), a.den * (b.den / common)};
}

Fraction multiply(Fraction a, Fraction b) {
    const auto g1 = loia::gcd(a.num, b.den);
    const auto g2 = loia::gcd(b.num, a.den);
    return {(a.num / g1) * (b.num / g2), (a.den / g2) * (b.den / g1)};
}

loia::String id_tag(ElementId id, bool ids) { return ids ? "#" + to_string(id) : loia::String{}; }

loia::String id_tag(const loia::Optional<ElementId> &id, bool ids) { return id ? id_tag(*id, ids) : loia::String{}; }

// User-authored text is always quoted and escaped in the summary, so it can never start a line such as a fake "Bar".
loia::String quote_text(loia::StrView text) { return '"' + escape_text(text, '"') + '"'; }

bool is_token(loia::StrView text) {
    return !text.empty() && loia::all_of(text.begin(), text.end(), [](char c) { return loia::is_ascii_alnum(c) || c == '_'; });
}

// "s1v2", "s1" or "" for whichever of the staff and voice indices is set.
loia::String track(int staff, int voice) {
    loia::String out;
    if (staff >= 0) loia::format_to(out, "s{}", staff + 1);
    if (voice >= 0) loia::format_to(out, "v{}", voice + 1);
    return out;
}

struct Summary {
    void append(loia::StrView part) {
        if (truncated) return;
        // Serialization replaces each invalid byte with a 3-byte U+FFFD, so repair before measuring against the cap.
        loia::String repaired;
        if (!valid_utf8(part)) {
            repaired = replace_invalid_utf8(part);
            part = repaired.view();
        }
        constexpr loia::StrView marker = "\n... [truncated]";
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

    loia::String text;
    bool truncated = false;
};

// The engine numbers an endpoint's bar in the selected score even outside the window; -1 means that score lacks the bar.
struct Bars {
    Json position(const Position &p) const {
        loia::JsonObject j = loia::JsonObject::sorted();
        j.set("measure", detail::one_based(p.measure_index));
        j.set("offset", format_fraction(p.offset));
        j.set("staff", detail::one_based(p.staff));
        j.set("voice", detail::one_based(p.voice));
        if (ids) j.set("measure_id", to_string(p.measure));
        return Json(loia::move(j));
    }

    loia::String label(const Position &p) const {
        const auto where = track(p.staff, p.voice);
        const auto bar = p.measure_index >= 0 ? loia::format("{}", static_cast<i64>(p.measure_index) + 1) : loia::String("?");
        return loia::format("{}@{}{}", bar, format_fraction(p.offset), where.empty() ? loia::String{} : "(" + where + ")");
    }

    bool ids = false;
};

Json notes(const loia::Vec<NoteMusic> &notes, bool ids, loia::String &label) {
    loia::JsonArray result;
    result.reserve(notes.size());
    for (const auto &note : notes) {
        loia::JsonObject j = loia::JsonObject::sorted();
        loia::String token;
        if (auto *pitch = loia::get_if<PitchedNote>(&note.pitch)) {
            token = spelling(pitch->concert);
            j.set("concert", token);
            j.set("written", spelling(pitch->written));
            j.set("midi", pitch->midi);
        } else {
            const auto &drum = loia::get<DrumNote>(note.pitch);
            token = loia::format("d{}", drum.key);
            j.set("drum", drum.key);
            if (drum.kit_name) j.set("kit_name", *drum.kit_name);
        }
        if (note.ghost) {
            j.set("ghost", true);
            token += "(ghost)";
        }
        if (note.dead) {
            j.set("dead", true);
            token += "(dead)";
        }
        if (note.head) {
            j.set("head", *note.head);
            token += loia::format("(head={})", *note.head);
        }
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
        if (note.incoming) {
            token = (ids ? "~" + id_tag(note.incoming->tie, true) + ":" : loia::String("~")) + token;
        }
        token += id_tag(note.id, ids);
        if (note.outgoing) token += "~" + id_tag(note.outgoing->tie, ids);
        if (!label.empty()) label += " ";
        label += token;
        result.emplace_back(loia::move(j));
    }
    if (notes.size() > 1) label = "[" + label + "]";
    return Json(loia::move(result));
}

Json graces(const loia::Vec<GraceMusic> &group, bool ids, loia::String &label) {
    loia::JsonArray result;
    result.reserve(group.size());
    for (const auto &g : group) {
        loia::String chord;
        const auto duration = format_fraction(g.written_duration);
        const auto kind = json_enum_name(g.kind);
        loia::JsonObject j = loia::JsonObject::sorted();
        j.set("kind", kind);
        j.set("duration", duration);
        j.set("notes", notes(g.notes, ids, chord));
        loia::format_to(label, "{}({}:{}){} ", kind, chord, duration, id_tag(g.chord, ids));
        if (ids) j.set("id", to_string(g.chord));
        result.emplace_back(loia::move(j));
    }
    return Json(loia::move(result));
}

void payload(const DynamicMark &mark, loia::JsonObject &j, loia::String &label, const Bars &) {
    j.set("type", "dynamic");
    j.set("value", mark.value);
    label = is_token(mark.value) ? mark.value : "dynamic " + quote_text(mark.value);
    if (mark.custom_text) {
        j.set("custom_text", *mark.custom_text);
        label += " " + quote_text(*mark.custom_text);
    }
}

void payload(const FermataMark &mark, loia::JsonObject &j, loia::String &label, const Bars &) {
    j.set("type", "fermata");
    j.set("symbol", mark.symbol);
    label = "fermata(" + mark.symbol + ")";
}

void payload(const HarmonyMark &mark, loia::JsonObject &j, loia::String &label, const Bars &) {
    j.set("type", "harmony");
    j.set("text", mark.text);
    label = "harmony " + quote_text(mark.text);
}

void payload(const TextMark &mark, loia::JsonObject &j, loia::String &label, const Bars &) {
    loia::StrView kind = "expression";
    if (mark.kind == TextMark::Kind::STAFF) kind = "staff_text";
    if (mark.kind == TextMark::Kind::SYSTEM) kind = "system_text";
    if (mark.kind == TextMark::Kind::REHEARSAL) kind = "rehearsal_mark";
    j.set("type", "text");
    j.set("kind", kind);
    j.set("text", mark.text);
    label = loia::format("{} {}", kind, quote_text(mark.text));
}

void payload(const ArticulationMark &mark, loia::JsonObject &j, loia::String &label, const Bars &) {
    j.set("type", "articulation");
    j.set("symbol", mark.symbol);
    if (mark.ornament) j.set("ornament", true);
    label = (mark.ornament ? "ornament(" : "artic(") + mark.symbol + ")";
}

void payload(const LyricMark &mark, loia::JsonObject &j, loia::String &label, const Bars &) {
    const auto verse = static_cast<i64>(mark.verse) + 1;
    j.set("type", "lyric");
    j.set("verse", verse);
    j.set("text", mark.text);
    label = loia::format("lyric[{}] {}", verse, quote_text(mark.text));
    if (mark.syllabic != "single") {
        j.set("syllabic", mark.syllabic);
        label += " " + mark.syllabic;
    }
    if (mark.melisma_ticks) {
        const auto m = format_fraction(*mark.melisma_ticks);
        j.set("melisma", m);
        label += " melisma=" + m;
    }
}

void payload(const ArpeggioMark &mark, loia::JsonObject &j, loia::String &label, const Bars &) {
    j.set("type", "arpeggio");
    j.set("subtype", mark.subtype);
    label = "arpeggio(" + mark.subtype + ")";
}

void payload(const TremoloMark &mark, loia::JsonObject &j, loia::String &label, const Bars &bars) {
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

void payload(const ClefMark &mark, loia::JsonObject &j, loia::String &label, const Bars &) {
    j.set("type", "clef");
    j.set("clef", mark.clef);
    label = "clef(" + mark.clef + ")";
}

void payload(const BarlineMark &mark, loia::JsonObject &j, loia::String &label, const Bars &) {
    j.set("type", "barline");
    j.set("subtype", mark.subtype);
    label = "barline(" + mark.subtype + ")";
}

// Staff and voice appear only where the scope has them. An instrument-wide marking keeps the staff it is anchored on,
// which may lie outside the selected staves.
Json marking(const MarkMusic &mark, const Bars &bars, loia::String &label) {
    const bool ids = bars.ids;
    loia::JsonObject j = loia::JsonObject::sorted();
    j.set("offset", format_fraction(mark.offset));
    loia::String prefix;
    switch (mark.scope) {
        case MarkScope::SYSTEM: j.set("scope", "system"); break;
        case MarkScope::INSTRUMENT: {
            j.set("scope", "instrument");
            if (mark.staff >= 0) j.set("staff", mark.staff + 1);
            const auto anchor = track(mark.staff, -1);
            prefix = anchor.empty() ? loia::String("inst ") : "inst(" + anchor + ") ";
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
    loia::String grace;
    if (mark.attachment) {
        loia::JsonObject attachment = loia::JsonObject::sorted();
        if (ids && mark.attachment->event) attachment.set("event", to_string(*mark.attachment->event));
        if (const auto &g = mark.attachment->grace) {
            const auto side = g->after ? "after" : "before";
            loia::JsonObject grace_obj = loia::JsonObject::sorted();
            grace_obj.set("side", side);
            grace_obj.set("ordinal", g->ordinal + 1);
            if (ids && g->chord) grace_obj.set("id", to_string(*g->chord));
            attachment.set("grace", Json(loia::move(grace_obj)));
            grace = loia::format("grace({}:{}) ", side, g->ordinal + 1);
        }
        if (!attachment.empty()) j.set("attachment", Json(loia::move(attachment)));
    }
    loia::String body;
    loia::visit([&](const auto &value) { payload(value, j, body, bars); }, mark.payload);
    label = loia::format("{}@{} {}{}{}", prefix, format_fraction(mark.offset), grace, body, id_tag(mark.id, ids));
    return Json(loia::move(j));
}

void span_detail(const SpanDetail &d, loia::JsonObject &j, loia::String &label) {
    if (d.direction) {
        j.set("direction", *d.direction);
        label += " " + *d.direction;
    }
    if (d.niente) {
        j.set("niente", true);
        label += " niente";
    }
    const loia::Pair<const char *, const loia::Optional<loia::String> *> text_fields[] = {
        {"text", &d.text}, {"begin_text", &d.begin_text}, {"continue_text", &d.continue_text}, {"end_text", &d.end_text}};
    for (const auto &[key, text] : text_fields) {
        if (!*text || (*text)->empty()) continue;
        j.set(key, **text);
        loia::format_to(label, " {}={}", key, quote_text(**text));
    }
    const loia::Pair<const char *, const loia::Optional<loia::String> *> hook_fields[] = {{"begin_hook", &d.begin_hook},
                                                                                          {"end_hook", &d.end_hook}};
    for (const auto &[key, hook] : hook_fields) {
        if (!*hook || (*hook)->empty()) continue;
        j.set(key, **hook);
        loia::format_to(label, " {}={}", key, **hook);
    }
}
} // namespace

Json music_result(const engrave::MusicWindow &w, bool ids) {
    Summary summary;
    if (w.score.excerpt) summary.append("Excerpt " + to_string(*w.score.excerpt) + "\n");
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

    Bars bars{.ids = ids};
    HashMap<loia::String, int> tuplets;
    for (const auto &s : w.staves) {
        const auto clef = s.clef.empty() ? loia::String{} : " clef=" + s.clef;
        loia::String transpose_str;
        if (s.transpose.chromatic != 0) {
            transpose_str = loia::format(" transpose={}", s.transpose.chromatic);
        } else if (s.transpose.diatonic != 0) {
            transpose_str = loia::format(" transpose={}/{}", s.transpose.diatonic, s.transpose.chromatic);
        }
        summary.append(loia::format("Staff {} {}{} time={} key={}{}\n", s.staff + 1, escape_text(s.part_name), clef,
                                    format_fraction(s.time_sig, false), s.key, transpose_str));
        loia::JsonObject staff = loia::JsonObject::sorted();
        staff.set("staff", s.staff + 1);
        staff.set("part_name", s.part_name);
        staff.set("instrument_id", s.instrument_id);
        staff.set("time_sig", format_fraction(s.time_sig, false));
        staff.set("key", s.key);
        staff.set("uses_drumset", s.uses_drumset);
        loia::JsonObject transpose = loia::JsonObject::sorted();
        transpose.set("chromatic", s.transpose.chromatic);
        transpose.set("diatonic", s.transpose.diatonic);
        staff.set("transpose", Json(loia::move(transpose)));
        if (!s.clef.empty()) staff.set("clef", s.clef);
        staves_arr.emplace_back(loia::move(staff));
    }
    for (const auto &t : w.tuplets) {
        int number = static_cast<int>(tuplets.size() + 1);
        const auto tid = to_string(t.id);
        tuplets[tid] = number;
        loia::JsonObject j = loia::JsonObject::sorted();
        j.set("group", number);
        j.set("actual", t.actual);
        j.set("normal", t.normal);
        j.set("base_duration", format_fraction(t.base_duration));
        if (ids) j.set("id", tid);
        tuplets_arr.emplace_back(loia::move(j));
    }
    for (const auto &m : w.measures) {
        loia::JsonObject bar = loia::JsonObject::sorted();
        bar.set("measure", m.measure.index + 1);
        bar.set("tick", format_fraction(m.measure.tick));
        bar.set("duration", format_fraction(m.measure.duration));
        bar.set("repeat_start", m.repeat_start);
        bar.set("repeat_end", m.repeat_end);
        bar.set("repeat_count", m.repeat_count);
        if (ids) bar.set("id", to_string(m.measure.id));

        summary.append(
            loia::format("Bar {}{} len={}", m.measure.index + 1, id_tag(m.measure.id, ids), format_fraction(m.measure.duration)));
        if (m.layout_break) {
            bar.set("layout_break", *m.layout_break);
            summary.append(loia::format(" break={}", *m.layout_break));
        }
        if (m.repeat_start) summary.append(" |:");
        loia::JsonArray sig_changes_arr;
        sig_changes_arr.reserve(m.signature_changes.size());
        for (const auto &s : m.signature_changes) {
            const auto offset = format_fraction(add(s.tick, {-m.measure.tick.num, m.measure.tick.den}));
            loia::JsonObject j = loia::JsonObject::sorted();
            j.set("type", s.type);
            j.set("tick", format_fraction(s.tick));
            j.set("offset", offset);
            j.set("staff", detail::one_based(s.staff));
            j.set("key", s.key);
            j.set("bpm", s.bpm);
            j.set("text", s.text);
            if (ids && s.id) j.set("id", to_string(*s.id));
            const auto tag = id_tag(s.id, ids);
            if (s.timesig) {
                const auto ts = format_fraction(*s.timesig, false);
                j.set("timesig", ts);
                summary.append(loia::format(" time(s{})={}@{}{}", s.staff + 1, ts, offset, tag));
            } else if (s.type == "KeySig") {
                summary.append(loia::format(" key(s{})={}@{}{}", s.staff + 1, s.key, offset, tag));
            } else if (s.type == "Tempo") {
                const auto words = s.text.empty() ? loia::String{} : quote_text(s.text) + " ";
                summary.append(loia::format(" tempo={}{}bpm@{}{}", words, s.bpm, offset, tag));
            }
            sig_changes_arr.emplace_back(loia::move(j));
        }
        bar.set("signature_changes", Json(loia::move(sig_changes_arr)));
        if (m.repeat_end) {
            summary.append(m.repeat_count > 2 ? loia::format(" :|x{}", m.repeat_count) : loia::String(" :|"));
        }
        if (!m.markings.empty()) {
            loia::JsonArray markings_arr;
            markings_arr.reserve(m.markings.size());
            summary.append("\n  marks:");
            const char *separator = " ";
            for (const auto &mark : m.markings) {
                loia::String label;
                markings_arr.push_back(marking(mark, bars, label));
                summary.append(separator + label);
                separator = " \xc2\xb7 ";
            }
            bar.set("markings", Json(loia::move(markings_arr)));
        }
        loia::JsonArray voices_arr;
        voices_arr.reserve(m.voices.size());
        for (const auto &v : m.voices) {
            loia::JsonArray events_arr;
            events_arr.reserve(v.events.size());
            summary.append(loia::format("\n  s{}v{}", v.staff + 1, v.voice + 1));
            Fraction end;
            loia::Vec<ElementId> open_tuplets;
            for (const auto &e : v.events) {
                const auto offset_str = format_fraction(e.offset);
                const auto written_str = format_fraction(e.written_duration);
                const auto elapsed_str = format_fraction(e.elapsed_duration);
                loia::JsonObject j = loia::JsonObject::sorted();
                j.set("offset", offset_str);
                j.set("duration", written_str);
                j.set("elapsed", elapsed_str);
                loia::String token;
                loia::String before, after;
                if (ids) j.set("id", to_string(e.id));
                if (auto *rest = loia::get_if<RestMusic>(&e.body)) {
                    token = "r";
                    j.set("rest", true);
                    j.set("measure_rest", rest->measure_rest);
                    if (rest->measure_repeat_count) {
                        j.set("measure_repeat_count", *rest->measure_repeat_count);
                        token = loia::format("repeat({})", *rest->measure_repeat_count);
                    }
                } else {
                    const auto &chord = loia::get<ChordMusic>(e.body);
                    j.set("notes", notes(chord.notes, ids, token));
                    if (!chord.before.empty()) j.set("grace_before", graces(chord.before, ids, before));
                    if (!chord.after.empty()) j.set("grace_after", graces(chord.after, ids, after));
                }
                if (!e.tuplet_path.empty()) {
                    loia::JsonArray tuplet_path_arr;
                    tuplet_path_arr.reserve(e.tuplet_path.size());
                    for (auto id : e.tuplet_path) tuplet_path_arr.emplace_back(tuplets.at(to_string(id)));
                    j.set("tuplet_path", Json(loia::move(tuplet_path_arr)));
                }
                usize shared = 0;
                const usize max_shared = loia::min(open_tuplets.size(), e.tuplet_path.size());
                while (shared < max_shared && open_tuplets[shared] == e.tuplet_path[shared]) ++shared;
                summary.append(loia::String::repeated(')', open_tuplets.size() - shared));
                summary.append(" ");
                if (e.offset != end) summary.append("@" + offset_str + " ");
                for (usize depth = shared; depth < e.tuplet_path.size(); ++depth) {
                    const auto &group = w.tuplets[tuplets.at(to_string(e.tuplet_path[depth])) - 1];
                    summary.append(loia::format("{}:{}{}(", group.actual, group.normal, id_tag(group.id, ids)));
                }
                summary.append(loia::format("{}{}:{}{}", before, token, written_str, id_tag(e.id, ids)));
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
                events_arr.emplace_back(loia::move(j));
            }
            summary.append(loia::String::repeated(')', open_tuplets.size()));
            loia::JsonObject voice_obj = loia::JsonObject::sorted();
            voice_obj.set("events", Json(loia::move(events_arr)));
            voice_obj.set("staff", v.staff + 1);
            voice_obj.set("voice", v.voice + 1);
            voices_arr.emplace_back(loia::move(voice_obj));
        }
        bar.set("voices", Json(loia::move(voices_arr)));
        summary.append("\n");
        measures_arr.emplace_back(loia::move(bar));
    }
    const auto first_bar = w.measures.empty() ? 0 : w.measures.front().measure.index;
    auto span = [&](const SpanMusic &s, loia::String &label) {
        loia::JsonObject j = loia::JsonObject::sorted();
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
            loia::format("{}{}{} {}-{}", continued ? "\xe2\x86\x90" : "", type, id_tag(s.id, ids), bars.label(s.start), bars.label(s.end));
        if (s.detail) span_detail(*s.detail, j, label);
        return j;
    };
    // Items are joined like marks: so the space-separated details of one spanner cannot read as the next one.
    const char *separator = " ";
    if (!w.spanners.empty()) summary.append("Spanners:");
    for (const auto &s : w.spanners) {
        loia::String label;
        spanners_arr.emplace_back(span(s, label));
        summary.append(separator + label);
        separator = " \xc2\xb7 ";
    }
    if (!w.spanners.empty()) summary.append("\n");
    separator = " ";
    if (!w.voltas.empty()) summary.append("Voltas:");
    for (const auto &v : w.voltas) {
        loia::String label;
        loia::JsonObject j = span(v.span, label);
        j.set("closed", v.closed);
        loia::JsonArray endings_arr;
        endings_arr.reserve(v.endings.size());
        for (int ending : v.endings) endings_arr.emplace_back(ending);
        Json endings_json(loia::move(endings_arr));
        summary.append(loia::format("{}{} endings={}{}", separator, label, loia::StrView(music::dump_json(endings_json)),
                                    v.closed ? " closed" : " open"));
        j.set("endings", loia::move(endings_json));
        separator = " \xc2\xb7 ";
        voltas_arr.emplace_back(loia::move(j));
    }
    if (summary.text.ends_with('\n')) summary.text.pop_back();
    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("excerpt", w.score.excerpt ? Json(to_string(*w.score.excerpt)) : Json(nullptr));
    out.set("measures", Json(loia::move(measures_arr)));
    out.set("ok", true);
    out.set("revision", loia::format("{}", w.revision));
    out.set("score", w.score.excerpt ? "excerpt" : "master");
    out.set("spanners", Json(loia::move(spanners_arr)));
    out.set("staves", Json(loia::move(staves_arr)));
    out.set("summary", loia::move(summary.text));
    out.set("tuplets", Json(loia::move(tuplets_arr)));
    out.set("voltas", Json(loia::move(voltas_arr)));
    return Json(loia::move(out));
}
} // namespace music::api
