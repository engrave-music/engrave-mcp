#include "phrase.h"

#include <cstdint>
#include <initializer_list>

#include <base/algo.h>
#include <base/charconv.h>
#include <base/fmt.h>
#include <base/optional.h>
#include <base/span.h>
#include <base/str_view.h>
#include <base/string.h>
#include <base/utility.h>
#include <base/vec.h>

#include "api_json_internal.h"
#include "types.h"
#include "utf8_text.h"

namespace music::api {
namespace {
using namespace engrave;
using base::StrView;

base::Unexpected<HostError> reject(const base::String &path, StrView expected) {
    auto message = base::format("{}: invalid phrase input; expected {}", path, expected);
    // Unknown field names may contain NUL. Preserve the original diagnostic prefix.
    if (const usize nul = message.find('\0'); nul != base::String::npos) message.resize(nul);
    return base::Unexpected(detail::invalid_error(base::move(message)));
}

base::String indexed(const base::String &path, usize i) { return base::format("{}[{}]", path, i); }

Result<void> fields(const Json &j, const base::String &path, std::initializer_list<StrView> keys) {
    const auto *obj = j.try_object();
    if (!obj) return reject(path, "an object");
    for (const auto &[key, value] : *obj) {
        base::ignore = value;
        if (base::find(keys.begin(), keys.end(), key.view()) == keys.end()) return reject(path + "." + key.view(), "a supported field");
    }
    return {};
}

Result<const Json *> required(const Json &j, const char *key, const base::String &path) {
    if (const Json *found = j.find(key)) return found;
    return reject(path + "." + key, "a required field");
}

Result<base::Span<const Json>> items(const Json &j, const base::String &path) {
    const auto *arr = j.try_array();
    if (!arr) return reject(path, "an array");
    return base::Span<const Json>{arr->data(), arr->size()};
}

Result<StrView> string(const Json &j, const base::String &path, usize limit = 4096) {
    const auto value = j.try_str();
    if (!value) return reject(path, "a string");
    if (utf8_exceeds_length(*value, limit)) return reject(path, base::format("at most {} Unicode characters", limit));
    return *value;
}

Result<int> number(const Json &j, const base::String &path, int low, int high) {
    const auto value = j.try_int<int>();
    if (!value || *value < low || *value > high) return reject(path, "an integer in range");
    return *value;
}

base::Optional<int> decimal(StrView token) {
    if (token.empty() || (token.starts_with('0') && token.size() > 1) || token.starts_with("-0")) return base::nullopt;
    const auto value = base::from_chars<int>(token);
    if (!value) return base::nullopt;
    return *value;
}

base::Optional<Fraction> fraction(StrView token) {
    const auto slash = token.find('/');
    if (slash == token.npos) return base::nullopt;
    const auto numerator = decimal(token.substr(0, slash));
    const auto denominator = decimal(token.substr(slash + 1));
    if (!numerator || !denominator || *numerator < 0 || *denominator <= 0) return base::nullopt;
    return Fraction{*numerator, *denominator};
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
    Dsl(StrView input, base::String content_path) : source(input), path(base::move(content_path)) {}

    Result<base::Vec<PhraseItem>> parse() {
        base::Vec<PhraseItem> items;
        for (auto token = peek(); !token.empty(); token = peek()) {
            item_index = items.size();
            member_index.reset();
            if (take('|')) {
                items.emplace_back(BarCheck{});
            } else if (is_tuplet_count(token)) {
                auto group = tuplet();
                if (!group) return base::Unexpected(base::move(group.error()));
                items.emplace_back(base::move(*group));
            } else {
                auto entry = event();
                if (!entry) return base::Unexpected(base::move(entry.error()));
                items.emplace_back(base::move(*entry));
            }
        }
        return items;
    }

private:
    static constexpr StrView whitespace = " \t\r\n";
    static constexpr StrView punctuation = "[]():~|";

    StrView source;
    base::String path;
    usize item_index = 0;
    base::Optional<usize> member_index;

    static base::String escape_token(StrView token) { return escape_text(utf8_abbrev(token, 32), '\''); }

    base::Unexpected<HostError> fail(StrView token, StrView reason, StrView expected) const {
        base::String where = base::format("item {}", item_index);
        if (member_index) base::format_to(where, ", member {}", *member_index);
        if (token.empty()) {
            where += ", end of content";
        } else {
            base::format_to(where, ", token '{}'", escape_token(token));
        }
        return base::Unexpected(detail::invalid_error(base::format("{} ({}): {}; expected {}", path, where, reason, expected)));
    }

    StrView peek() {
        source.remove_prefix(base::min(source.size(), source.find_first_not_of(whitespace)));
        if (source.empty()) return {};
        if (punctuation.find(source.front()) != StrView::npos) return source.substr(0, 1);
        return source.substr(0, source.find_first_of(" \t\r\n[]():~|"));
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
        if (!take(c)) return fail(peek(), "unexpected input", base::format("'{}'", c));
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
        const auto step = token.empty() ? names.npos : names.find(token.front());
        if (step == names.npos) return fail(token, "invalid pitch", "a spelled pitch such as Eb4, drum d36, or rest r");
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
        return SpelledPitch{static_cast<StepName>(step), alter, *octave};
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
        const auto *const it = base::find(first, last, name);
        const auto value = it == last ? fraction(name) : Fraction{1, 1LL << (it - first)};
        if (!value || !value->num) {
            return fail(token, "invalid duration",
                        "w, h, q, e, s, 32, 64, or a positive fraction such as 3/8 with canonical decimal terms");
        }
        const auto numerator = value->num * ((2 << dots) - 1);
        const auto denominator = value->den * (1 << dots);
        const auto divisor = base::gcd(numerator, denominator);
        if (numerator / divisor > INT32_MAX || denominator / divisor > INT32_MAX) {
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
            if (!member) return base::Unexpected(base::move(member.error()));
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
        if (!written_duration) return base::Unexpected(base::move(written_duration.error()));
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

    Result<base::Vec<PhraseGrace>> graces(bool after) {
        base::Vec<PhraseGrace> result;
        for (;;) {
            const auto token = peek();
            const auto kind = detail::grace_kind(token);
            if (!kind || after != token.starts_with("after")) return result;
            next();
            if (auto open = expect('('); !open) return base::Unexpected(base::move(open.error()));
            const auto notes_token = peek();
            auto entry = chord(grace_denominator(*kind), false);
            if (!entry) return base::Unexpected(base::move(entry.error()));
            if (entry->notes.empty()) return fail(notes_token, "invalid grace", "a note or chord");
            if (auto close = expect(')'); !close) return base::Unexpected(base::move(close.error()));
            PhraseGrace grace{*kind, entry->written_duration, {}};
            for (const auto &note : entry->notes) grace.notes.push_back(note.pitch);
            result.push_back(base::move(grace));
        }
    }

    Result<PhraseEvent> event() {
        auto before = graces(false);
        if (!before) return base::Unexpected(base::move(before.error()));
        auto result = chord(4);
        if (!result) return result;
        result->before = base::move(*before);
        auto after = graces(true);
        if (!after) return base::Unexpected(base::move(after.error()));
        result->after = base::move(*after);
        return result;
    }

    Result<TupletGroup> tuplet() {
        auto actual = tuplet_count();
        if (!actual) return base::Unexpected(base::move(actual.error()));
        if (auto separator = expect(':'); !separator) return base::Unexpected(base::move(separator.error()));
        auto normal = tuplet_count();
        if (!normal) return base::Unexpected(base::move(normal.error()));
        if (auto open = expect('('); !open) return base::Unexpected(base::move(open.error()));
        TupletGroup result{*actual, *normal, {}};
        if (const auto token = peek(); token == ")") return fail(token, "empty tuplet", "a note, chord, or rest");
        while (!take(')')) {
            member_index = result.members.size();
            const auto token = peek();
            if (token.empty()) return fail(token, "unclosed tuplet", "')'");
            if (is_tuplet_count(token) || token == "|") return fail(token, "invalid tuplet member", "a note, chord, or rest");
            auto entry = event();
            if (!entry) return base::Unexpected(base::move(entry.error()));
            result.members.push_back(base::move(*entry));
        }
        member_index.reset();
        return result;
    }
};

Result<PhraseLane> lane(const Json &j, const base::String &path, const Outline &outline) {
    if (auto checked = fields(j, path, {"measure", "offset", "staff", "voice", "pitch_mode", "content"}); !checked) {
        return base::Unexpected(base::move(checked.error()));
    }
    auto measure_field = required(j, "measure", path);
    if (!measure_field) return base::Unexpected(base::move(measure_field.error()));
    auto measure = number(**measure_field, path + ".measure", 1, outline.measure_count);
    if (!measure) return base::Unexpected(base::move(measure.error()));
    PhraseLane result;
    result.start.measure = outline.measures[static_cast<usize>(*measure - 1)].id;
    if (j.contains("offset")) {
        const auto at = path + ".offset";
        auto token = string(json_at(j, "offset"), at);
        if (!token) return base::Unexpected(base::move(token.error()));
        if (*token != "0") {
            const auto value = fraction(*token);
            if (!value) return reject(at, "a nonnegative fraction such as 3/8 with canonical decimal terms");
            result.start.offset = *value;
        }
    }
    if (j.contains("staff")) {
        auto staff = number(json_at(j, "staff"), path + ".staff", 1, INT32_MAX);
        if (!staff) return base::Unexpected(base::move(staff.error()));
        result.start.staff = *staff - 1;
    }
    if (j.contains("voice")) {
        auto voice = number(json_at(j, "voice"), path + ".voice", 1, 4);
        if (!voice) return base::Unexpected(base::move(voice.error()));
        result.start.voice = *voice - 1;
    }
    if (j.contains("pitch_mode")) {
        auto mode = string(json_at(j, "pitch_mode"), path + ".pitch_mode");
        if (!mode) return base::Unexpected(base::move(mode.error()));
        if (*mode == "written") {
            result.domain = PitchDomain::Written;
        } else if (*mode != "concert") {
            return reject(path + ".pitch_mode", "concert or written");
        }
    }
    auto content_field = required(j, "content", path);
    if (!content_field) return base::Unexpected(base::move(content_field.error()));
    auto content_path = path + ".content";
    auto content = string(**content_field, content_path, 65536);
    if (!content) return base::Unexpected(base::move(content.error()));
    auto parsed = Dsl(*content, base::move(content_path)).parse();
    if (!parsed) return base::Unexpected(base::move(parsed.error()));
    result.items = base::move(*parsed);
    return result;
}
} // namespace

namespace detail {

Result<engrave::Phrase> decode_phrase(base::Span<const Json> lanes, const engrave::Outline &outline, engrave::ScoreSel score) {
    engrave::Phrase phrase{score, {}};
    if (lanes.empty()) return reject("lanes", "at least one lane");
    for (usize i = 0; i < lanes.size(); ++i) {
        auto parsed = lane(lanes[i], indexed("lanes", i), outline);
        if (!parsed) return base::Unexpected(base::move(parsed.error()));
        phrase.lanes.push_back(base::move(*parsed));
    }
    return phrase;
}

} // namespace detail

Result<engrave::Phrase> decode_phrase(const Json &lanes, const engrave::Outline &outline, engrave::ScoreSel score) {
    auto array = items(lanes, "lanes");
    if (!array) return base::Unexpected(base::move(array.error()));
    return detail::decode_phrase(*array, outline, score);
}
} // namespace music::api
