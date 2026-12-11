module engrave_mcp.host;

import engrave;
import engrave_mcp.json;
import engrave_mcp.types;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.text;

namespace music::api {
namespace {
using namespace engrave;
using loia::StrView;

loia::Unexpected<HostError> reject(StrView path, StrView expected) {
    return loia::Unexpected(detail::field_error(path, "invalid phrase input", expected));
}

loia::Optional<int> decimal(StrView token) { return detail::canonical_decimal<int>(token); }

// Phrase positions and durations are nonnegative and keep both terms within the engine's i32 tick arithmetic.
bool phrase_terms(Fraction f) noexcept { return f.num >= 0 && f.num <= max_i32 && f.den <= max_i32; }

loia::Optional<Fraction> fraction(StrView token) {
    const auto value = detail::parse_fraction(token);
    if (!value || !phrase_terms(*value)) return loia::nullopt;
    return value;
}

int grace_denominator(GraceKind kind) {
    switch (kind) {
        case GraceKind::Grace4: return 4;
        case GraceKind::Grace16:
        case GraceKind::Grace16After: return 16;
        case GraceKind::Grace32:
        case GraceKind::Grace32After: return 32;
        default: return 8;
    }
}

struct Dsl {
    Dsl(StrView input, loia::String content_path) : source(input), path(loia::move(content_path)) {}

    Result<loia::Vec<PhraseItem>> parse() {
        loia::Vec<PhraseItem> items;
        for (auto token = peek(); !token.empty(); token = peek()) {
            item_index = items.size();
            member_index.reset();
            if (take('|')) {
                items.emplace_back(BarCheck{});
            } else if (is_tuplet_count(token)) {
                auto group = tuplet();
                if (!group) return loia::Unexpected(loia::move(group.error()));
                items.emplace_back(loia::move(*group));
            } else {
                auto entry = event();
                if (!entry) return loia::Unexpected(loia::move(entry.error()));
                items.emplace_back(loia::move(*entry));
            }
        }
        return items;
    }

private:
    static constexpr StrView whitespace = " \t\r\n";
    static constexpr StrView punctuation = "[]():~|";

    StrView source;
    loia::String path;
    usize item_index = 0;
    loia::Optional<usize> member_index;

    static loia::String escape_token(StrView token) { return escape_text(utf8_abbrev(token, 32), '\''); }

    loia::Unexpected<HostError> fail(StrView token, StrView reason, StrView expected) const {
        loia::String where = loia::format("item {}", item_index);
        if (member_index) loia::format_to(where, ", member {}", *member_index);
        if (token.empty()) {
            where += ", end of content";
        } else {
            loia::format_to(where, ", token '{}'", escape_token(token));
        }
        return loia::Unexpected(detail::invalid_error(loia::format("{} ({}): {}; expected {}", path, where, reason, expected)));
    }

    StrView peek() {
        source.remove_prefix(source.find_first_not_of(whitespace).value_or(source.size()));
        if (source.empty()) return {};
        if (punctuation.contains(source.front())) return source.substr(0, 1);
        return source.substr(0, source.find_first_of(" \t\r\n[]():~|").value_or(source.size()));
    }

    StrView next() {
        const auto token = peek();
        source.remove_prefix(token.size());
        return token;
    }

    bool take(char c) {
        const auto token = peek();
        if (token.size() != 1 || token.front() != c) return false;
        source.remove_prefix(1);
        return true;
    }

    Result<void> expect(char c) {
        if (!take(c)) return fail(peek(), "unexpected input", loia::format("'{}'", c));
        return {};
    }

    static bool is_tuplet_count(StrView token) {
        return !token.empty() && (token.front() == '-' || (token.front() >= '0' && token.front() <= '9'));
    }

    Result<int> tuplet_count() {
        const auto token = next();
        const auto value = decimal(token);
        if (!value || *value <= 0) return fail(token, "invalid tuplet count", "a positive canonical decimal integer");
        return *value;
    }

    Result<EntryPitch> pitch(StrView token) const {
        if (token.starts_with('d')) {
            const auto key = decimal(token.substr(1));
            if (!key || *key < 0 || *key > 127) return fail(token, "invalid drum key", "a canonical decimal integer from d0 to d127");
            return DrumKey{*key};
        }
        constexpr StrView names = "CDEFGAB";
        const auto step = token.empty() ? loia::nullopt : names.find(token.front());
        if (!step) return fail(token, "invalid pitch", "a spelled pitch such as Eb4, drum d36, or rest r");
        auto spelling = token.substr(1);
        int alter = 0;
        if (spelling.starts_with('#') || spelling.starts_with('b')) {
            const char accidental = spelling.front();
            while (spelling.starts_with(accidental)) {
                alter += accidental == '#' ? 1 : -1;
                spelling.remove_prefix(1);
            }
        }
        const auto octave = decimal(spelling);
        if (!octave) return fail(token, "invalid octave", "a canonical decimal integer after the pitch letter and accidentals");
        if (alter < -3 || alter > 3 || *octave < -2 || *octave > 10) {
            return fail(token, "invalid pitch", "at most three sharps or flats and an octave from -2 to 10");
        }
        return SpelledPitch{static_cast<StepName>(*step), alter, *octave};
    }

    Result<Fraction> duration(int default_denominator) {
        if (!take(':')) return Fraction{1, default_denominator};
        const auto token = next();
        auto name = token;
        int dots = 0;
        while (name.ends_with('.')) {
            ++dots;
            name.remove_suffix(1);
        }
        if (dots > 2) return fail(token, "invalid duration", "at most two duration dots");
        constexpr StrView names[]{"w", "h", "q", "e", "s", "32", "64"};
        const auto *const first = names;
        const auto *const last = names + (sizeof(names) / sizeof(names[0]));
        const auto *const it = loia::find(first, last, name);
        const auto value = it == last ? fraction(name) : Fraction{1, 1LL << (it - first)};
        if (!value || !value->num) {
            return fail(token, "invalid duration",
                        "w, h, q, e, s, 32, 64, or a positive fraction such as 3/8 with canonical decimal terms");
        }
        const auto numerator = value->num * ((2 << dots) - 1);
        const auto denominator = value->den * (1 << dots);
        const auto divisor = loia::gcd(numerator, denominator);
        if (numerator / divisor > max_i32 || denominator / divisor > max_i32) {
            return fail(token, "invalid duration", "a duration representable in engine ticks");
        }
        return Fraction{numerator / divisor, denominator / divisor};
    }

    Result<PhraseEvent> chord(int default_denominator, bool allow_tie = true) {
        PhraseEvent result;
        const bool bracket = take('[');
        do {
            const auto token = next();
            if (bracket && token.empty()) return fail(token, "unclosed chord", "a chord member or ']'");
            if (token == "r") {
                if (bracket) return fail(token, "invalid chord member", "a spelled pitch or drum key");
                if (take('~')) return fail("~", "invalid tie", "a note or chord; rests cannot be tied");
                break;
            }
            auto member = pitch(token);
            if (!member) return loia::Unexpected(loia::move(member.error()));
            if (!result.notes.empty() && result.notes.front().pitch.index() != member->index()) {
                return fail(token, "mixed chord", "all spelled pitches or all drum keys");
            }
            const bool tied = take('~');
            if (tied && !allow_tie) return fail("~", "invalid tie", "no tie on a grace note or chord");
            result.notes.push_back({*member, tied});
        } while (bracket && !take(']'));

        const bool chord_tie = bracket && take('~');
        if (chord_tie && !allow_tie) return fail("~", "invalid tie", "no tie on a grace note or chord");
        auto written_duration = duration(default_denominator);
        if (!written_duration) return loia::Unexpected(loia::move(written_duration.error()));
        result.written_duration = *written_duration;
        const bool trailing_tie = take('~');
        if (trailing_tie) {
            if (!allow_tie) return fail("~", "invalid tie", "no tie on a grace note or chord");
            if (result.notes.empty()) return fail("~", "invalid tie", "a note or chord; rests cannot be tied");
        }
        if (trailing_tie || chord_tie) {
            for (auto &note : result.notes) note.tie_to_next = true;
        }
        return result;
    }

    Result<loia::Vec<PhraseGrace>> graces(bool after) {
        loia::Vec<PhraseGrace> result;
        for (;;) {
            const auto token = peek();
            const auto kind = json_enum_find<GraceKind>(token);
            if (!kind || after != token.starts_with("after")) return result;
            next();
            if (auto open = expect('('); !open) return loia::Unexpected(loia::move(open.error()));
            const auto notes_token = peek();
            auto entry = chord(grace_denominator(*kind), false);
            if (!entry) return loia::Unexpected(loia::move(entry.error()));
            if (entry->notes.empty()) return fail(notes_token, "invalid grace", "a note or chord");
            if (auto close = expect(')'); !close) return loia::Unexpected(loia::move(close.error()));
            PhraseGrace grace{*kind, entry->written_duration, {}};
            for (const auto &note : entry->notes) grace.notes.push_back(note.pitch);
            result.push_back(loia::move(grace));
        }
    }

    Result<PhraseEvent> event() {
        auto before = graces(false);
        if (!before) return loia::Unexpected(loia::move(before.error()));
        auto result = chord(4);
        if (!result) return result;
        result->before = loia::move(*before);
        auto after = graces(true);
        if (!after) return loia::Unexpected(loia::move(after.error()));
        result->after = loia::move(*after);
        return result;
    }

    Result<TupletGroup> tuplet() {
        auto actual = tuplet_count();
        if (!actual) return loia::Unexpected(loia::move(actual.error()));
        if (auto separator = expect(':'); !separator) return loia::Unexpected(loia::move(separator.error()));
        auto normal = tuplet_count();
        if (!normal) return loia::Unexpected(loia::move(normal.error()));
        if (auto open = expect('('); !open) return loia::Unexpected(loia::move(open.error()));
        TupletGroup result{*actual, *normal, {}};
        if (const auto token = peek(); token == ")") return fail(token, "empty tuplet", "a note, chord, or rest");
        while (!take(')')) {
            member_index = result.members.size();
            const auto token = peek();
            if (token.empty()) return fail(token, "unclosed tuplet", "')'");
            if (is_tuplet_count(token) || token == "|") return fail(token, "invalid tuplet member", "a note, chord, or rest");
            auto entry = event();
            if (!entry) return loia::Unexpected(loia::move(entry.error()));
            result.members.push_back(loia::move(*entry));
        }
        member_index.reset();
        return result;
    }
};

Result<PhraseLane> lane(const Json &j, const loia::String &path) {
    auto wire = detail::decode_phrase_lane(j, path);
    if (!wire) return loia::Unexpected(loia::move(wire.error()));
    PhraseLane result;
    result.start.measure_index = wire->measure - 1;
    if (wire->offset) {
        if (!phrase_terms(*wire->offset)) {
            return reject(path + ".offset", "a nonnegative fraction such as 3/8 with canonical decimal terms");
        }
        result.start.offset = *wire->offset;
    }
    if (wire->staff) result.start.staff = *wire->staff - 1;
    if (wire->voice) result.start.voice = *wire->voice - 1;
    if (wire->pitch_mode == detail::args_wire::PitchModeWire::WRITTEN) result.domain = PitchDomain::Written;
    auto parsed = Dsl(wire->content, path + ".content").parse();
    if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
    result.items = loia::move(*parsed);
    return result;
}
} // namespace

Result<engrave::Phrase> decode_phrase(loia::Span<const Json> lanes, engrave::ScoreSel score) {
    engrave::Phrase phrase{score, {}};
    if (lanes.empty()) return reject("lanes", "at least one lane");
    phrase.lanes.reserve(lanes.size());
    for (usize i = 0; i < lanes.size(); ++i) {
        auto parsed = lane(lanes[i], loia::format("lanes[{}]", i));
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        phrase.lanes.push_back(loia::move(*parsed));
    }
    return phrase;
}

Result<void> resolve_phrase_measures(engrave::Phrase &phrase, loia::Span<const engrave::ElementId> ids) {
    for (usize i = 0; i < phrase.lanes.size(); ++i) {
        auto &start = phrase.lanes[i].start;
        const auto index = static_cast<usize>(start.measure_index);
        if (index >= ids.size()) return reject(loia::format("lanes[{}].measure", i), "an integer in range");
        start.measure = ids[index];
    }
    return {};
}

} // namespace music::api
