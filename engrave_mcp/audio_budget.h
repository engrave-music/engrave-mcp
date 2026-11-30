#pragma once

#include "types.h"

namespace music::api {

// PreparedAudio::run encodes straight into host staging, so the staged file
// is the only copy and may use the whole export budget.
inline constexpr u64 audio_file_budget(u64 output_budget) noexcept { return output_budget; }

// Cumulative writes include header rewrites, unlike the file extent. This is a
// write-traffic limit, not additional disk space; the file cap remains strict.
inline constexpr u64 audio_write_budget(u64 file_budget) noexcept {
    constexpr u64 rewrite_slack = 1024 * 1024;
    constexpr u64 maximum = ~u64(0);
    return file_budget > maximum - rewrite_slack ? maximum : file_budget + rewrite_slack;
}

} // namespace music::api
