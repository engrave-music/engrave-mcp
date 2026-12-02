#pragma once

#include <engrave/music.h>
#include <loia/span.h>

#include "api_json.h"

namespace music::api {

Result<engrave::Phrase> decode_phrase(loia::Span<const Json> lanes, const engrave::Outline &outline, engrave::ScoreSel score);

} // namespace music::api
