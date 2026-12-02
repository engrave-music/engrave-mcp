#pragma once

#include <loia/time.h>

#include "types.h"

namespace music::api {

// Shared by the live transport, export and runtime_info contract.
inline constexpr usize transport_request_limit = 4 * 1024 * 1024;
// One JSON-RPC response line, including its newline.
inline constexpr usize transport_response_limit = 16 * 1024 * 1024;
// Host-built error messages (exception text, destinations) stay within this many bytes.
inline constexpr usize diagnostic_max_bytes = 16384;

// Argument limits published in tools.json and enforced by the decoders.
inline constexpr usize document_max_chars = 128;
inline constexpr usize segment_kind_max_chars = 128;
inline constexpr usize text_max_chars = 4096;
inline constexpr usize long_text_max_chars = 65536;
// Padded base64 of engrave::max_input_bytes; host_api.cpp checks the relation.
inline constexpr usize base64_max_chars = 11184812;
inline constexpr usize batch_max_ops = 1024;
inline constexpr i32 window_max_measures = 128;
inline constexpr i32 max_voices = 4;
// engrave::max_query_results; api_json.cpp checks the relation.
inline constexpr usize query_max_results = 4096;

inline constexpr usize owner_queue_limit = 64;
inline constexpr usize max_open_documents = 16;

struct ExportLimits {
    u64 output_bytes = 1024ull * 1024 * 1024;
    loia::Duration deadline = loia::Duration::ms(120000);
};

} // namespace music::api
