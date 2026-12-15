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

// Phrase positions and durations are nonnegative and keep both terms within the engine's i32 tick arithmetic.
bool phrase_terms(Fraction f) noexcept { return f.num >= 0 && f.num <= max_i32 && f.den <= max_i32; }

// "<path> (item I[, member M], token 'T'): <reason>; expected <expected>", with the notes this tool words itself.
HostError content_error(StrView path, PhraseTextError::Kind kind, usize item, loia::Optional<usize> member, StrView token, StrView reason,
                        StrView expected) {
    loia::String where = loia::format("item {}", item);
    if (member) loia::format_to(where, ", member {}", *member);
    if (token.empty()) {
        where += ", end of content";
    } else {
        loia::format_to(where, ", token '{}'", escape_text(utf8_abbrev(token, 32), '\''));
    }
    loia::String what;
    switch (kind) {
        case PhraseTextError::Kind::VOICE_PREFIX:
            what = "voice prefix belongs on the lane's staff and voice fields, not inside content";
            break;
        case PhraseTextError::Kind::REPEAT_BARLINE: what = "repeat barlines use score_edit set_repeat_barlines, not phrase content"; break;
        case PhraseTextError::Kind::MEASURE_REPEAT:
            what = "measure repeats (repeat(n)) cannot be written in score_write_phrase; enter the repeated notes directly";
            break;
        case PhraseTextError::Kind::SYNTAX: what = loia::format("{}; expected {}", reason, expected); break;
    }
    return detail::invalid_error(loia::format("{} ({}): {}", path, where, what));
}

Result<loia::Vec<PhraseItem>> content(StrView text, const loia::String &path) {
    auto items = parse_phrase(text);
    if (!items) {
        const auto &error = items.error();
        return loia::Unexpected(content_error(path, error.kind, error.item, error.member, error.token, error.reason, error.expected));
    }
    // The engine reads a measure repeat; this tool does not write one.
    for (usize i = 0; i < items->size(); ++i) {
        if (loia::holds_alternative<MeasureRepeat>((*items)[i])) {
            return loia::Unexpected(content_error(path, PhraseTextError::Kind::MEASURE_REPEAT, i, {}, "repeat(", {}, {}));
        }
    }
    return loia::move(*items);
}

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
    auto parsed = content(wire->content, path + ".content");
    if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
    result.items = loia::move(*parsed);
    return result;
}
} // namespace

Result<engrave::Phrase> decode_phrase(loia::Span<const Json> lanes, engrave::ScoreSel score) {
    engrave::Phrase phrase{score, {}, {}};
    if (lanes.empty()) return reject("lanes", "at least one lane");
    phrase.lanes.reserve(lanes.size());
    for (usize i = 0; i < lanes.size(); ++i) {
        auto parsed = lane(lanes[i], loia::format("lanes[{}]", i));
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        phrase.lanes.push_back(loia::move(*parsed));
    }
    return phrase;
}

Result<loia::Vec<engrave::Op>> decode_phrase_markings(loia::Span<const Json> markings, const ValueCatalogue &catalogue) {
    if (markings.size() > batch_max_ops) {
        return loia::Unexpected(detail::invalid_error(loia::format("markings must be an array of at most {} markings", batch_max_ops)));
    }
    loia::Vec<engrave::Op> ops;
    ops.reserve(markings.size());
    for (usize i = 0; i < markings.size(); ++i) {
        auto mark = decode_add_marking(markings[i], loia::format("markings[{}]", i), catalogue, 0);
        if (!mark) return loia::Unexpected(loia::move(mark.error()));
        ops.push_back(loia::move(*mark));
    }
    return ops;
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
