#pragma once

#include <engrave/music.h>
#include <loia/span.h>

#include "api_json.h"

namespace music::api {

Json music_result(const engrave::MusicWindow &, bool ids);

Result<engrave::Phrase> decode_phrase(const Json &lanes, const engrave::Outline &outline, engrave::ScoreSel score);

namespace detail {
Result<engrave::Phrase> decode_phrase(loia::Span<const Json> lanes, const engrave::Outline &outline, engrave::ScoreSel score);
} // namespace detail

} // namespace music::api
