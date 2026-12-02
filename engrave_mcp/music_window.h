#pragma once

#include <engrave/music.h>

#include "api_json.h"

namespace music::api {

// The score_read_music result: structured bars plus the one-line-per-row text summary.
Json music_result(const engrave::MusicWindow &, bool ids);

} // namespace music::api
