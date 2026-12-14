module engrave_mcp.host;

import engrave;
import engrave_mcp.json;
import engrave_mcp.types;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.mem;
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
            if (item_index == 0 && is_voice_prefix(token)) {
                return fail_note(token, "voice prefix belongs on the lane's staff and voice fields, not inside content");
            }
            if (source.starts_with(":|")) {
                return fail_note(":|", "repeat barlines use score_edit set_repeat_barlines, not phrase content");
            }
            if (token == "repeat" && followed_by(token, '(')) {
                return fail_note("repeat(",
                                 "measure repeats (repeat(n)) cannot be written in score_write_phrase; enter the repeated notes directly");
            }
            if (take('|')) {
                items.emplace_back(BarCheck{});
            } else if (take('@')) {
                const auto off_token = next();
                const auto off = fraction(off_token);
                if (!off) return fail(off_token, "invalid offset", "a nonnegative fraction such as 0 or 1/4");
                items.emplace_back(OffsetSeek{*off});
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
    static constexpr StrView punctuation = "[]():~|@";
    static constexpr int max_tuplet_depth = 8;

    StrView source;
    loia::String path;
    usize item_index = 0;
    loia::Optional<usize> member_index;

    static loia::String escape_token(StrView token) { return escape_text(utf8_abbrev(token, 32), '\''); }

    loia::String format_where(StrView token) const {
        loia::String where = loia::format("item {}", item_index);
        if (member_index) loia::format_to(where, ", member {}", *member_index);
        if (token.empty()) {
            where += ", end of content";
        } else {
            loia::format_to(where, ", token '{}'", escape_token(token));
        }
        return where;
    }

    loia::Unexpected<HostError> fail(StrView token, StrView reason, StrView expected) const {
        return loia::Unexpected(
            detail::invalid_error(loia::format("{} ({}): {}; expected {}", path, format_where(token), reason, expected)));
    }

    loia::Unexpected<HostError> fail_note(StrView token, StrView note) const {
        return loia::Unexpected(detail::invalid_error(loia::format("{} ({}): {}", path, format_where(token), note)));
    }

    StrView peek() {
        source.remove_prefix(source.find_first_not_of(whitespace).value_or(source.size()));
        if (source.empty()) return {};
        if (punctuation.contains(source.front())) return source.substr(0, 1);
        return source.substr(0, source.find_first_of(" \t\r\n[]():~|@").value_or(source.size()));
    }

    bool followed_by(StrView token, char c) const {
        auto rest = source.substr(token.size());
        rest.remove_prefix(rest.find_first_not_of(whitespace).value_or(rest.size()));
        return !rest.empty() && rest.front() == c;
    }

    static bool is_voice_prefix(StrView token) {
        if (!token.starts_with('s')) return false;
        usize i = 1;
        while (i < token.size() && token[i] >= '0' && token[i] <= '9') ++i;
        if (i == 1 || i >= token.size() || token[i] != 'v') return false;
        const usize v_start = ++i;
        while (i < token.size() && token[i] >= '0' && token[i] <= '9') ++i;
        return i > v_start && i == token.size();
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

    bool take_adjacent(char c) {
        if (source.empty() || source.front() != c) return false;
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
            const auto key = detail::parse_drum_key(token);
            if (!key) return fail(token, key.error().reason, key.error().expected);
            return DrumKey{*key};
        }
        constexpr StrView names = "CDEFGAB";
        if (token.empty() || !names.contains(token.front())) {
            return fail(token, "invalid pitch", "a spelled pitch such as Eb4, drum d36, or rest r");
        }
        const auto spelled = detail::parse_spelled_pitch(token);
        if (!spelled) return fail(token, spelled.error().reason, spelled.error().expected);
        return *spelled;
    }

    Result<Fraction> duration(int default_denominator) {
        // Looking for the suffix skips whitespace; an event without one keeps it, so a following "~" stays a
        // separate leading tie instead of becoming this event's adjacent trailing tie.
        const auto before = source;
        if (peek() != ":" || source.starts_with(":|")) {
            source = before;
            return Fraction{1, default_denominator};
        }
        source.remove_prefix(1);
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
        const bool leading_tie = take('~');
        if (leading_tie && !allow_tie) return fail("~", "invalid tie", "no tie on a grace note or chord");
        const bool bracket = take('[');
        do {
            const bool member_incoming = bracket ? take('~') : false;
            if (member_incoming && !allow_tie) return fail("~", "invalid tie", "no tie on a grace note or chord");
            const auto token = next();
            if (bracket && token.empty()) return fail(token, "unclosed chord", "a chord member or ']'");
            if (token == "@") return fail(token, "invalid offset jump", "offset jumps (@...) are only allowed between top-level items");
            if (token == "r") {
                if (bracket) return fail(token, "invalid chord member", "a spelled pitch or drum key");
                if (leading_tie || take_adjacent('~')) return fail("~", "invalid tie", "a note or chord; rests cannot be tied");
                break;
            }
            auto member = pitch(token);
            if (!member) return loia::Unexpected(loia::move(member.error()));
            if (!result.notes.empty() && result.notes.front().pitch.index() != member->index()) {
                return fail(token, "mixed chord", "all spelled pitches or all drum keys");
            }
            const bool tied = take_adjacent('~');
            if (tied && !allow_tie) return fail("~", "invalid tie", "no tie on a grace note or chord");
            result.notes.push_back(PhraseNote{.pitch = *member, .tie_to_next = tied, .tie_from_prev = leading_tie || member_incoming});
        } while (bracket && !take(']'));

        const bool chord_tie = bracket && take_adjacent('~');
        if (chord_tie && !allow_tie) return fail("~", "invalid tie", "no tie on a grace note or chord");
        auto written_duration = duration(default_denominator);
        if (!written_duration) return loia::Unexpected(loia::move(written_duration.error()));
        result.written_duration = *written_duration;
        const bool trailing_tie = take_adjacent('~');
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
        const auto head = peek();
        if (source.starts_with(":|")) {
            return fail_note(":|", "repeat barlines use score_edit set_repeat_barlines, not phrase content");
        }
        if (head == "repeat" && followed_by(head, '(')) {
            return fail_note("repeat(",
                             "measure repeats (repeat(n)) cannot be written in score_write_phrase; enter the repeated notes directly");
        }
        auto before = graces(false);
        if (!before) return loia::Unexpected(loia::move(before.error()));
        auto result = chord(4);
        if (!result) return result;
        result->before = loia::move(*before);
        auto after = graces(true);
        if (!after) return loia::Unexpected(loia::move(after.error()));
        result->after = loia::move(*after);
        if (take('(')) {
            const auto spec = next();
            const auto value = spec.starts_with("elapsed=") ? fraction(spec.substr(8)) : loia::nullopt;
            if (!value || !value->num) {
                return fail(spec, "invalid elapsed annotation", "elapsed=<positive fraction> such as (elapsed=1/24)");
            }
            if (auto close = expect(')'); !close) return loia::Unexpected(loia::move(close.error()));
            result->expected_elapsed = *value;
        }
        return result;
    }

    Result<TupletGroup> tuplet(int depth = 1) {
        if (depth > max_tuplet_depth) {
            return fail(peek(), "tuplet nesting too deep", "at most 8 nested tuplet levels");
        }
        auto actual = tuplet_count();
        if (!actual) return loia::Unexpected(loia::move(actual.error()));
        if (auto separator = expect(':'); !separator) return loia::Unexpected(loia::move(separator.error()));
        auto normal = tuplet_count();
        if (!normal) return loia::Unexpected(loia::move(normal.error()));
        if (auto open = expect('('); !open) return loia::Unexpected(loia::move(open.error()));
        TupletGroup result{*actual, *normal, {}};
        if (const auto token = peek(); token == ")") return fail(token, "empty tuplet", "a note, chord, or rest (or nested tuplet)");
        const auto prev_member = member_index;
        while (!take(')')) {
            member_index = result.members.size();
            const auto token = peek();
            if (token.empty()) return fail(token, "unclosed tuplet", "')'");
            if (token == "|") return fail(token, "invalid tuplet member", "a note, chord, or rest (or nested tuplet)");
            if (token == "@") return fail(token, "invalid offset jump", "offset jumps (@...) are only allowed outside tuplets");
            if (is_tuplet_count(token)) {
                auto inner = tuplet(depth + 1);
                if (!inner) return loia::Unexpected(loia::move(inner.error()));
                result.members.emplace_back(loia::make_arc<const TupletGroup>(loia::move(*inner)));
            } else {
                auto entry = event();
                if (!entry) return loia::Unexpected(loia::move(entry.error()));
                result.members.emplace_back(loia::move(*entry));
            }
        }
        member_index = prev_member;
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

Result<engrave::Phrase> decode_phrase(loia::Span<const Json> lanes, engrave::ScoreSel score, loia::Span<const Json> markings,
                                      const ValueCatalogue &catalogue) {
    engrave::Phrase phrase{score, {}, {}};
    if (lanes.empty()) return reject("lanes", "at least one lane");
    if (markings.size() > batch_max_ops) {
        return loia::Unexpected(detail::invalid_error(loia::format("markings must be an array of at most {} markings", batch_max_ops)));
    }
    phrase.lanes.reserve(lanes.size());
    for (usize i = 0; i < lanes.size(); ++i) {
        auto parsed = lane(lanes[i], loia::format("lanes[{}]", i));
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        phrase.lanes.push_back(loia::move(*parsed));
    }
    phrase.markings.reserve(markings.size());
    for (usize i = 0; i < markings.size(); ++i) {
        auto mark = decode_add_marking(markings[i], loia::format("markings[{}]", i), catalogue, 0);
        if (!mark) return loia::Unexpected(loia::move(mark.error()));
        phrase.markings.push_back(loia::move(*mark));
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
